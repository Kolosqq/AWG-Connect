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
	firstRoute  sync.Once
	pump        sync.WaitGroup
	packets     chan tunRead
	recycle     chan []byte
	ticker      *time.Ticker
	port        portLease
	policy      *endpointPolicy
	redirect    *redirector
	diagnostics flowDiagnostics
	dnsMu       sync.Mutex
	query       dnsRequest
	pending     bool
	lastRequest time.Time
}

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
	log.Printf("AWG ChatGPT flow decisions (noSystemDNS/mismatch/noTunnelDNS/sameAddress/replacement): chatgpt=%v codex=%v unidentified=%d reservationError=%d",
		d.attempts[chatGPTOwner], d.attempts[codexOwner], d.unidentified, d.reservationError)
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
			ticker: time.NewTicker(2 * time.Second),
			policy: &endpointPolicy{now: time.Now},
			query:  dnsRequest{local: netip.AddrPortFrom(local, 0), resolver: netip.AddrPortFrom(resolver, 53)},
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

func (p *chatGPTTunnel) selectPeer(flow Flow) netip.Addr {
	key := tcp4Tuple{local: flow.Local.Addr().As4(), remote: flow.Peer.Addr().As4(),
		localPort: flow.Local.Port(), remotePort: flow.Peer.Port()}
	category := processCategory(findOwner(readTCPTable(), key))
	switch category {
	case chatGPTOwner, codexOwner:
		peer, status := p.policy.replacement(flow)
		p.diagnostics.attempts[category][status]++
		p.diagnostics.changed = true
		return peer
	case unknownOwner:
		p.diagnostics.unidentified++
		p.diagnostics.changed = true
	}
	return netip.Addr{}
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

func (p *chatGPTTunnel) dnsPacket(now time.Time) []byte {
	p.policy.mu.RLock()
	validUntil := p.policy.validUntil
	p.policy.mu.RUnlock()
	p.dnsMu.Lock()
	defer p.dnsMu.Unlock()
	if p.ctx.Err() != nil || now.Before(validUntil.Add(-5*time.Second)) || now.Sub(p.lastRequest) < 2*time.Second {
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
	p.lastRequest, p.pending = now, true
	return packet
}

func (p *chatGPTTunnel) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	for {
		select {
		case <-p.ctx.Done():
			return 0, io.ErrClosedPipe
		case now := <-p.ticker.C:
			p.diagnostics.report(now)
			if query := p.dnsPacket(now); len(query) != 0 {
				sizes[0] = copy(bufs[0][offset:], query)
				return 1, nil
			}
		case read, ok := <-p.packets:
			if !ok {
				return 0, io.ErrClosedPipe
			}
			if len(read.packet) == 0 {
				return 0, read.err
			}
			sizes[0] = copy(bufs[0][offset:], read.packet)
			p.recycle <- read.buffer
			if p.redirect.translate(bufs[0][offset:offset+sizes[0]], false) {
				p.firstRoute.Do(func() { log.Println("AWG ChatGPT IPv4 flow redirected inside tunnel") })
			}
			return 1, read.err
		}
	}
}

func (p *chatGPTTunnel) Write(bufs [][]byte, offset int) (int, error) {
	for i, buffer := range bufs {
		packet := buffer[offset:]
		p.dnsMu.Lock()
		consumed := p.pending && p.policy.acceptDNS(p.query, packet)
		if consumed {
			p.pending = false
			p.firstDNS.Do(func() { log.Println("AWG ChatGPT DNS answer received inside tunnel") })
		}
		p.dnsMu.Unlock()
		if consumed {
			continue
		}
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
