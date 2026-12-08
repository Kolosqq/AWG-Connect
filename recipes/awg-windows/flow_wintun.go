package main

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"io"
	"log"
	"net"
	"net/netip"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/amnezia-vpn/amneziawg-go/v3/tun"
	"github.com/amnezia-vpn/amneziawg-windows/v3/conf"
)

type chatGPTTunnel struct {
	tun.Device
	ctx         context.Context
	cancel      context.CancelFunc
	stop        sync.Once
	firstDNS    sync.Once
	firstLookup sync.Once
	firstExpiry sync.Once
	firstRoute  sync.Once
	pump        sync.WaitGroup
	packets     chan tunRead
	recycle     chan []byte
	ticker      *time.Ticker
	port        portLease
	policy      *endpointPolicy
	flowOwner   func(Flow) int
	redirect    *redirector
	diagnostics flowDiagnostics
	dnsMu       sync.Mutex
	query       dnsRequest
	pending     bool
	dnsAnswers  chan []netip.Addr
	deadline    <-chan time.Time
	waiting     [][]byte
	answer      []netip.Addr
}

const dnsLookupTimeout = 750 * time.Millisecond
const maxWaitingForDNS = 32

type flowDiagnostics struct {
	lastReport       time.Time
	changed          bool
	attempts         [2][endpointStatusCount]uint64
	unidentified     uint64
	reservationError uint64
}

func (d *flowDiagnostics) report(now time.Time) {
	if !d.changed || now.Sub(d.lastReport) < 5*time.Second {
		return
	}
	d.lastReport = now
	d.changed = false
	log.Printf("AWG ChatGPT flow decisions (noTunnelDNS/sameAddress/replacement): chatgpt=%v codex=%v unidentified=%d reservationError=%d",
		d.attempts[chatGPTOwner][noTunnelDNS:], d.attempts[codexOwner][noTunnelDNS:], d.unidentified, d.reservationError)
}

type tunRead struct {
	buffer []byte
	packet []byte
	err    error
}

func withChatGPTDNS(native tun.Device, config string, addresses []conf.IPCidr) tun.Device {
	resolver := chatGPTResolver(config)
	if !resolver.IsValid() || native.BatchSize() != 1 {
		return native
	}
	for _, cidr := range addresses {
		local, ok := netip.AddrFromSlice(cidr.IP.To4())
		if !ok {
			continue
		}
		ctx, cancel := context.WithCancel(context.Background())
		p := &chatGPTTunnel{
			Device: native, ctx: ctx, cancel: cancel, packets: make(chan tunRead), recycle: make(chan []byte, 1),
			ticker:     time.NewTicker(2 * time.Second),
			policy:     &endpointPolicy{now: time.Now},
			flowOwner:  classifyTunnelFlow,
			query:      dnsRequest{local: netip.AddrPortFrom(local, 0), resolver: netip.AddrPortFrom(resolver, 53)},
			dnsAnswers: make(chan []netip.Addr, 1),
		}
		p.redirect = &redirector{selectPeer: p.selectPeer, reserve: p.reservePort}
		p.pump.Add(2)
		go p.readNative()
		go p.refreshSystemAddress()
		log.Println("AWG ChatGPT tunnel DNS enabled (IPv4 TCP)")
		return p
	}
	return native
}

func chatGPTResolver(config string) netip.Addr {
	for _, line := range strings.Split(config, "\n") {
		if value, ok := strings.CutPrefix(strings.TrimSpace(line), "# AWG-ChatGPT-DNS: "); ok {
			ip, err := netip.ParseAddr(value)
			if err == nil && ip.Is4() && ip.IsGlobalUnicast() {
				return ip
			}
		}
	}
	return netip.Addr{}
}

func classifyTunnelFlow(flow Flow) int {
	key := tcp4Tuple{local: flow.Local.Addr().As4(), remote: flow.Peer.Addr().As4(),
		localPort: flow.Local.Port(), remotePort: flow.Peer.Port()}
	return processCategory(findOwner(readTCPTable(), key))
}

func (p *chatGPTTunnel) selectPeer(flow Flow) (netip.Addr, bool) {
	peer, status := p.policy.replacement(flow)
	if status == noSystemDNS || status == systemDNSMismatch {
		return netip.Addr{}, false
	}
	category := p.flowOwner(flow)
	switch category {
	case chatGPTOwner, codexOwner:
		p.diagnostics.attempts[category][status]++
		p.diagnostics.changed = true
		return peer, status == noTunnelDNS
	case unknownOwner:
		p.diagnostics.unidentified++
		p.diagnostics.changed = true
	}
	return netip.Addr{}, false
}

func (p *chatGPTTunnel) reservePort(ip netip.Addr) (portLease, error) {
	lease, err := reserveWindowsPort(ip)
	if err != nil {
		p.diagnostics.reservationError++
	}
	return lease, err
}

func (p *chatGPTTunnel) refreshSystemAddress() {
	defer p.pump.Done()
	ticker := time.NewTicker(30 * time.Second)
	defer ticker.Stop()
	for {
		ctx, cancel := context.WithTimeout(p.ctx, 3*time.Second)
		addresses, err := net.DefaultResolver.LookupNetIP(ctx, "ip4", "chatgpt.com")
		cancel()
		if err == nil {
			for i, address := range addresses {
				addresses[i] = address.Unmap()
			}
		}
		p.policy.mu.Lock()
		if err != nil {
			addresses = nil
		}
		p.policy.originals = addresses
		p.policy.mu.Unlock()
		select {
		case <-p.ctx.Done():
			return
		case <-ticker.C:
		}
	}
}

func (p *chatGPTTunnel) readNative() {
	defer p.pump.Done()
	defer close(p.packets)
	buffer := make([]byte, 65535)
	sizes := [1]int{}
	for {
		n, err := p.Device.Read([][]byte{buffer}, sizes[:], 0)
		if n == 0 && err == nil {
			continue
		}
		read := tunRead{buffer: buffer, packet: buffer[:sizes[0]], err: err}
		if n == 0 {
			read.packet = nil
		}
		select {
		case <-p.ctx.Done():
			return
		case p.packets <- read:
		}
		if err != nil {
			return
		}
		select {
		case <-p.ctx.Done():
			return
		case buffer = <-p.recycle:
		}
	}
}

func (p *chatGPTTunnel) dnsPacket() []byte {
	p.dnsMu.Lock()
	defer p.dnsMu.Unlock()
	if p.ctx.Err() != nil {
		return nil
	}
	if p.port == nil {
		port, err := reserveBoundPort(p.query.local.Addr(), syscall.SOCK_DGRAM, syscall.IPPROTO_UDP)
		if err != nil {
			return nil
		}
		p.port = port
		p.query.local = netip.AddrPortFrom(p.query.local.Addr(), port.Port())
	}
	var id [2]byte
	if _, err := rand.Read(id[:]); err != nil {
		return nil
	}
	p.query.id = binary.BigEndian.Uint16(id[:])
	packet, err := p.query.packet()
	if err != nil {
		return nil
	}
	p.pending = true
	return packet
}

func (p *chatGPTTunnel) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	for {
		if p.ctx.Err() != nil {
			return 0, io.ErrClosedPipe
		}
		if len(p.waiting) != 0 && p.deadline == nil {
			packet := p.waiting[0]
			p.waiting[0] = nil
			p.waiting = p.waiting[1:]
			// A zero-TTL reply only serves connections queued for this lookup.
			result := p.redirect.route(packet, false, func(flow Flow) (netip.Addr, bool) {
				return replacementFromAnswer(flow, p.answer), false
			})
			if len(p.waiting) == 0 {
				p.answer = nil
			}
			p.logRedirect(result)
			sizes[0] = copy(bufs[0][offset:], packet)
			return 1, nil
		}
		select {
		case <-p.ctx.Done():
			return 0, io.ErrClosedPipe
		case now := <-p.ticker.C:
			p.diagnostics.report(now)
		case p.answer = <-p.dnsAnswers:
			p.deadline = nil
		case <-p.deadline:
			p.dnsMu.Lock()
			p.pending = false
			select {
			case p.answer = <-p.dnsAnswers:
			default:
				p.firstExpiry.Do(func() { log.Println("AWG ChatGPT in-tunnel DNS lookup timed out") })
			}
			p.dnsMu.Unlock()
			p.deadline = nil
		case read, ok := <-p.packets:
			if !ok {
				return 0, io.ErrClosedPipe
			}
			if len(read.packet) == 0 {
				return 0, read.err
			}
			sizes[0] = copy(bufs[0][offset:], read.packet)
			p.recycle <- read.buffer
			packet := bufs[0][offset : offset+sizes[0]]
			result := p.redirect.route(packet, false, p.redirect.selectPeer)
			if result != waitForDNS || read.err != nil {
				p.logRedirect(result)
				return 1, read.err
			}
			if len(p.waiting) >= maxWaitingForDNS {
				continue
			}
			p.waiting = append(p.waiting, append([]byte(nil), packet...))
			if p.deadline == nil {
				if query := p.dnsPacket(); len(query) != 0 {
					p.firstLookup.Do(func() { log.Println("AWG ChatGPT in-tunnel DNS lookup started for pending TCP") })
					p.deadline = time.After(dnsLookupTimeout)
					sizes[0] = copy(bufs[0][offset:], query)
					return 1, nil
				}
			}
		}
	}
}

func (p *chatGPTTunnel) logRedirect(result packetRoute) {
	if result == redirectPacket {
		p.firstRoute.Do(func() { log.Println("AWG ChatGPT IPv4 flow redirected inside tunnel") })
	}
}

func (p *chatGPTTunnel) Write(bufs [][]byte, offset int) (int, error) {
	for i, buffer := range bufs {
		packet := buffer[offset:]
		p.dnsMu.Lock()
		if p.pending {
			if addresses, ok := p.policy.acceptDNS(p.query, packet); ok {
				p.pending = false
				p.dnsAnswers <- addresses
				p.dnsMu.Unlock()
				p.firstDNS.Do(func() { log.Println("AWG ChatGPT DNS answer received inside tunnel") })
				continue
			}
		}
		p.dnsMu.Unlock()
		p.redirect.translate(packet, true)
		n, err := p.Device.Write(bufs[i:i+1], offset)
		if err != nil || n != 1 {
			return i + n, err
		}
	}
	return len(bufs), nil
}

func (p *chatGPTTunnel) Close() error {
	var err error
	p.stop.Do(func() {
		p.cancel()
		p.ticker.Stop()
		err = p.Device.Close()
		p.pump.Wait()
		p.dnsMu.Lock()
		if p.port != nil {
			_ = p.port.Close()
		}
		p.pending = false
		p.dnsMu.Unlock()
		p.redirect.close()
	})
	return err
}
