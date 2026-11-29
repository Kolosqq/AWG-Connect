package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net/netip"
	"testing"
)

type testLease struct {
	port   uint16
	closed bool
}

func (p *testLease) Port() uint16 { return p.port }
func (p *testLease) Close() error {
	p.closed = true
	return nil
}

func TestConcurrentConnectionsToSameReplacement(t *testing.T) {
	local := netip.MustParseAddrPort("192.0.2.90:55000")
	peerA := netip.MustParseAddrPort("198.51.100.7:443")
	peerB := netip.MustParseAddrPort("198.51.100.8:443")
	replacement := netip.MustParseAddrPort("203.0.113.17:443")
	ordinary := netip.MustParseAddrPort("192.0.2.90:55123")
	var leases []*testLease
	r := &redirector{
		selectPeer: func(f Flow) (netip.Addr, bool) {
			if f.Local == local && (f.Peer == peerA || f.Peer == peerB) {
				return replacement.Addr(), false
			}
			return netip.Addr{}, false
		},
		reserve: func(netip.Addr) (portLease, error) {
			l := &testLease{port: 60000 + uint16(len(leases))}
			leases = append(leases, l)
			return l, nil
		},
	}
	for i, peer := range []netip.AddrPort{peerA, peerB, peerA} {
		port := uint16(60000 + i%2)
		syn := tcpPacket(local, peer, 2, nil)
		if !r.translate(syn, false) {
			t.Fatal("selected SYN was not translated")
		}
		wire := netip.AddrPortFrom(local.Addr(), port)
		verifyPacket(t, syn, tcpPacket(wire, replacement, 2, nil))
		payload := []byte("test application data")
		response := tcpPacket(replacement, wire, 0x18, payload)
		if !r.translate(response, true) {
			t.Fatal("response did not find the selected flow")
		}
		verifyPacket(t, response, tcpPacket(peer, local, 0x18, payload))
	}
	if len(leases) != 2 {
		t.Fatal("SYN retransmission did not reuse its reservation")
	}
	outbound := tcpPacket(ordinary, replacement, 2, nil)
	inbound := tcpPacket(replacement, ordinary, 0x12, nil)
	for i, packet := range [][]byte{outbound, inbound} {
		prior := bytes.Clone(packet)
		if r.translate(packet, i == 1) || !bytes.Equal(packet, prior) {
			t.Fatal("ordinary traffic was affected")
		}
	}
	r.close()
	for _, p := range leases {
		if !p.closed {
			t.Fatal("port reservation survived tunnel teardown")
		}
	}
	packet := tcpPacket(local, peerA, 2, nil)
	if r.translate(packet, false) {
		t.Fatal("tunnel teardown allowed a new mapping")
	}
}

func TestUnavailableReservationPreservesPacket(t *testing.T) {
	a := netip.MustParseAddrPort("192.0.2.90:55000")
	b := netip.MustParseAddrPort("198.51.100.7:443")
	p := tcpPacket(a, b, 2, nil)
	expected := bytes.Clone(p)
	r := &redirector{
		selectPeer: func(Flow) (netip.Addr, bool) { return netip.MustParseAddr("203.0.113.17"), false },
		reserve:    func(netip.Addr) (portLease, error) { return nil, errors.New("busy") },
	}
	if r.translate(p, false) || !bytes.Equal(p, expected) {
		t.Fatal("failed reservation changed traffic")
	}
	r.reserve = func(netip.Addr) (portLease, error) { return &testLease{port: 60000}, nil }
	if r.translate(p, false) || !bytes.Equal(p, expected) {
		t.Fatal("SYN retransmission was redirected after original SYN went through")
	}
}

func TestReusedTupleRechecksOwner(t *testing.T) {
	local := netip.MustParseAddrPort("192.0.2.90:55000")
	peer := netip.MustParseAddrPort("198.51.100.7:443")
	replacement := netip.MustParseAddrPort("203.0.113.17:443")
	allowed := true
	lease := &testLease{port: 60000}
	r := &redirector{
		selectPeer: func(Flow) (netip.Addr, bool) {
			if allowed {
				return replacement.Addr(), false
			}
			return netip.Addr{}, false
		},
		reserve: func(netip.Addr) (portLease, error) { return lease, nil },
	}
	if !r.translate(tcpPacket(local, peer, 2, nil), false) {
		t.Fatal("initial packet should be redirected")
	}
	allowed = false
	newSYN := tcpPacket(local, peer, 2, nil)
	binary.BigEndian.PutUint32(newSYN[24:28], 1234)
	updateChecksums(newSYN[:20], newSYN[20:])
	if r.translate(newSYN, false) {
		t.Fatal("new flow inherited the previous owner's redirect")
	}
	oldWire := netip.AddrPortFrom(local.Addr(), lease.Port())
	if r.translate(tcpPacket(replacement, oldWire, 0x12, nil), true) || lease.closed {
		t.Fatal("old reply was translated or its source port was released prematurely")
	}
	r.close()
	if !lease.closed {
		t.Fatal("retired port survived disconnect")
	}
}
