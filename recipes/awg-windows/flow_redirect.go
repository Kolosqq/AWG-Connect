package main

import (
	"encoding/binary"
	"net/netip"
	"sync"
	"time"
)

type portLease interface {
	Port() uint16
	Close() error
}

// Each redirected tuple uses an exclusive local port so ordinary Winsock flows
// cannot collide with it. Closed tuples retain their reservation during quarantine.
type redirector struct {
	selectPeer func(Flow) (netip.Addr, bool)
	reserve    func(netip.Addr) (portLease, error)

	mu        sync.Mutex
	closed    bool
	forward   map[Flow]*redirectedFlow
	reverse   map[Flow]*redirectedFlow
	retired   []retiredPort
	passed    map[Flow]passedSYN
	lastSweep time.Time
}

type redirectedFlow struct {
	original                    Flow
	wire                        Flow
	lease                       portLease
	initialSequence             uint32
	lastPacket                  time.Time
	finSent, finReceived, reset bool
}

type retiredPort struct {
	lease     portLease
	releaseAt time.Time
}

type passedSYN struct {
	sequence uint32
	at       time.Time
}

type packetRoute int

const (
	passPacket packetRoute = iota
	redirectPacket
	waitForDNS
)

func (r *redirector) translate(packet []byte, inbound bool) bool {
	return r.route(packet, inbound, r.selectPeer) == redirectPacket
}

func (r *redirector) route(packet []byte, inbound bool, selectPeer func(Flow) (netip.Addr, bool)) packetRoute {
	ip, tcp, flow, ok := parseIPv4TCP(packet, inbound)
	if !ok {
		return passPacket
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return passPacket
	}
	now := time.Now()
	r.sweep(now)
	if inbound {
		mapping := r.reverse[flow]
		if mapping == nil {
			return passPacket
		}
		peer := mapping.original.Peer.Addr().As4()
		copy(ip[12:16], peer[:])
		binary.BigEndian.PutUint16(tcp[2:4], mapping.original.Local.Port())
		mapping.finReceived = mapping.finReceived || tcp[13]&1 != 0
		mapping.reset = mapping.reset || tcp[13]&4 != 0
		mapping.lastPacket = now
	} else {
		mapping := r.forward[flow]
		const tcpSynWithoutAck = 0x02
		syn := tcp[13]&0x12 == tcpSynWithoutAck
		sequence := binary.BigEndian.Uint32(tcp[4:8])
		if mapping != nil && syn && mapping.initialSequence != sequence {
			r.retire(mapping, now)
			mapping = nil
		}
		if mapping == nil {
			if !syn || flow.Peer.Port() != 443 || len(r.forward)+len(r.retired) >= 256 {
				return passPacket
			}
			if previous, seen := r.passed[flow]; seen && previous.sequence == sequence {
				return passPacket
			}
			if len(r.passed) >= 4096 {
				return passPacket
			}
			peer, lookup := selectPeer(flow)
			if lookup {
				return waitForDNS
			}
			mapping = r.reserveFlow(flow, sequence, peer)
			if mapping == nil {
				if r.passed == nil {
					r.passed = make(map[Flow]passedSYN)
				}
				r.passed[flow] = passedSYN{sequence: sequence, at: now}
				return passPacket
			}
			delete(r.passed, flow)
		}
		peer := mapping.wire.Peer.Addr().As4()
		copy(ip[16:20], peer[:])
		binary.BigEndian.PutUint16(tcp[0:2], mapping.wire.Local.Port())
		mapping.finSent = mapping.finSent || tcp[13]&1 != 0
		mapping.reset = mapping.reset || tcp[13]&4 != 0
		mapping.lastPacket = now
	}
	updateChecksums(ip, tcp)
	return redirectPacket
}

func (r *redirector) retire(mapping *redirectedFlow, now time.Time) {
	delete(r.forward, mapping.original)
	delete(r.reverse, mapping.wire)
	r.retired = append(r.retired, retiredPort{lease: mapping.lease, releaseAt: now.Add(2 * time.Minute)})
}

func (r *redirector) sweep(now time.Time) {
	if now.Sub(r.lastSweep) < time.Second {
		return
	}
	r.lastSweep = now
	for flow, syn := range r.passed {
		if now.Sub(syn.at) >= 2*time.Minute {
			delete(r.passed, flow)
		}
	}
	for _, mapping := range r.forward {
		if (mapping.reset || mapping.finSent && mapping.finReceived) && now.Sub(mapping.lastPacket) >= 2*time.Minute ||
			now.Sub(mapping.lastPacket) >= 2*time.Hour {
			r.retire(mapping, now)
		}
	}
	keep := r.retired[:0]
	for _, port := range r.retired {
		if now.Before(port.releaseAt) {
			keep = append(keep, port)
		} else {
			_ = port.lease.Close()
		}
	}
	r.retired = keep
}

func parseIPv4TCP(packet []byte, inbound bool) (ip, tcp []byte, flow Flow, ok bool) {
	if len(packet) < 40 || packet[0]>>4 != 4 || packet[9] != 6 ||
		binary.BigEndian.Uint16(packet[6:8])&0x3fff != 0 {
		return nil, nil, Flow{}, false
	}
	header := int(packet[0]&15) * 4
	length := int(binary.BigEndian.Uint16(packet[2:4]))
	if header < 20 || length < header+20 || length > len(packet) {
		return nil, nil, Flow{}, false
	}
	ip, tcp = packet[:header], packet[header:length]
	if header := int(tcp[12]>>4) * 4; header < 20 || header > len(tcp) {
		return nil, nil, Flow{}, false
	}
	a := netip.AddrPortFrom(netip.AddrFrom4([4]byte(ip[12:16])), binary.BigEndian.Uint16(tcp))
	b := netip.AddrPortFrom(netip.AddrFrom4([4]byte(ip[16:20])), binary.BigEndian.Uint16(tcp[2:4]))
	if inbound {
		a, b = b, a
	}
	return ip, tcp, Flow{Local: a, Peer: b}, true
}

func (r *redirector) reserveFlow(flow Flow, initialSequence uint32, peer netip.Addr) *redirectedFlow {
	if !peer.Is4() || peer == flow.Peer.Addr() || !peer.IsGlobalUnicast() {
		return nil
	}
	lease, err := r.reserve(flow.Local.Addr())
	if err != nil {
		return nil
	}
	wire := Flow{
		Local: netip.AddrPortFrom(flow.Local.Addr(), lease.Port()),
		Peer:  netip.AddrPortFrom(peer, flow.Peer.Port()),
	}
	if wire.Local.Port() == 0 || wire.Local.Port() == flow.Local.Port() || r.reverse[wire] != nil {
		_ = lease.Close()
		return nil
	}
	mapping := &redirectedFlow{original: flow, wire: wire, lease: lease, initialSequence: initialSequence}
	if r.forward == nil {
		r.forward = make(map[Flow]*redirectedFlow)
		r.reverse = make(map[Flow]*redirectedFlow)
	}
	r.forward[flow], r.reverse[wire] = mapping, mapping
	return mapping
}

func (r *redirector) close() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.closed = true
	for _, mapping := range r.forward {
		_ = mapping.lease.Close()
	}
	for _, port := range r.retired {
		_ = port.lease.Close()
	}
	r.retired = nil
	clear(r.forward)
	clear(r.reverse)
	clear(r.passed)
}
