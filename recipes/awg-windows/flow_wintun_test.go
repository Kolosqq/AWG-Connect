package main

import (
	"bytes"
	"context"
	"io"
	"net/netip"
	"testing"
	"time"

	"github.com/amnezia-vpn/amneziawg-go/v3/tun"
	"golang.org/x/net/dns/dnsmessage"
)

type blockedWintun struct {
	tun.Device
	done chan struct{}
}

func TestFlowOwnerLookupOnlyForChatGPTDestinations(t *testing.T) {
	chatGPT := netip.MustParseAddrPort("198.51.100.31:443")
	flow := Flow{Local: netip.MustParseAddrPort("192.0.2.30:54000"), Peer: chatGPT}
	calls := 0
	device := &chatGPTTunnel{
		policy: &endpointPolicy{now: time.Now},
		flowOwner: func(Flow) int {
			calls++
			return codexOwner
		},
	}
	if peer, lookup := device.selectPeer(flow); peer.IsValid() || lookup || calls != 0 {
		t.Fatal("missing system DNS results must not trigger a TCP owner lookup")
	}
	device.policy.originals = []netip.Addr{chatGPT.Addr()}
	unrelated := flow
	unrelated.Peer = netip.MustParseAddrPort("203.0.113.77:443")
	if peer, lookup := device.selectPeer(unrelated); peer.IsValid() || lookup || calls != 0 {
		t.Fatal("unrelated HTTPS traffic must not trigger a TCP owner lookup")
	}
	if peer, lookup := device.selectPeer(flow); peer.IsValid() || !lookup || calls != 1 {
		t.Fatal("a matching Codex connection should trigger in-tunnel DNS")
	}
}

func TestZeroTTLDNSOnlyServesPendingConnections(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	query := dnsRequest{
		local:    netip.MustParseAddrPort("192.0.2.30:59000"),
		resolver: netip.MustParseAddrPort("192.0.2.53:53"),
	}
	original := netip.MustParseAddrPort("198.51.100.31:443")
	replacement := netip.MustParseAddrPort("203.0.113.19:443")
	nextPort := uint16(60000)
	device := &chatGPTTunnel{
		Device: &blockedWintun{done: make(chan struct{})},
		ctx:    ctx, cancel: cancel, ticker: time.NewTicker(time.Hour),
		packets: make(chan tunRead, 2), recycle: make(chan []byte, 2),
		query: query, port: &testLease{port: query.local.Port()}, dnsAnswers: make(chan []netip.Addr, 1),
		policy: &endpointPolicy{now: time.Now, originals: []netip.Addr{original.Addr()}},
		flowOwner: func(flow Flow) int {
			if flow.Local.Port() < 55000 {
				return codexOwner
			}
			return otherOwner
		},
		redirect: &redirector{reserve: func(netip.Addr) (portLease, error) {
			nextPort++
			return &testLease{port: nextPort}, nil
		}},
	}
	device.redirect.selectPeer = device.selectPeer
	defer device.Close()
	addPacket := func(sourcePort uint16) []byte {
		syn := tcpPacket(netip.AddrPortFrom(query.local.Addr(), sourcePort), original, 2, nil)
		device.packets <- tunRead{buffer: syn, packet: syn}
		return syn
	}
	readPacket := func() []byte {
		t.Helper()
		defer func() {
			for len(device.recycle) > 0 {
				<-device.recycle
			}
		}()
		buf := make([]byte, 1500)
		sizes := [1]int{}
		if n, err := device.Read([][]byte{buf}, sizes[:], 0); n != 1 || err != nil {
			t.Fatalf("read failed: %d, %v", n, err)
		}
		return buf[:sizes[0]]
	}
	readQuery := func() dnsmessage.Message {
		t.Helper()
		packet := readPacket()
		var message dnsmessage.Message
		if len(packet) < 28 || packet[9] != 17 || message.Unpack(packet[28:]) != nil ||
			len(message.Questions) != 1 || message.Questions[0].Name != chatGPTHost {
			t.Fatal("expected an in-tunnel DNS lookup")
		}
		return message
	}

	addPacket(54001)
	dns := readQuery()
	addPacket(54002)
	control := addPacket(55001)
	if got := readPacket(); !bytes.Equal(got, control) {
		t.Fatal("ordinary traffic was delayed by the DNS lookup")
	}
	dns.Response = true
	dns.Answers = []dnsmessage.Resource{{
		Header: dnsmessage.ResourceHeader{Name: chatGPTHost, Class: dnsmessage.ClassINET, TTL: 0},
		Body:   &dnsmessage.AResource{A: replacement.Addr().As4()},
	}}
	payload, err := dns.Pack()
	if err != nil {
		t.Fatal(err)
	}
	reply := udp4Packet(query.resolver, query.local, payload)
	if n, err := device.Write([][]byte{reply}, 0); n != 1 || err != nil {
		t.Fatalf("zero-TTL DNS response was not consumed: %d, %v", n, err)
	}
	for i := 0; i < 2; i++ {
		_, _, flow, ok := parseIPv4TCP(readPacket(), false)
		if !ok || flow.Peer != replacement {
			t.Fatal("queued connection did not use the zero-TTL answer")
		}
	}
	pending := addPacket(54003)
	readQuery()
	if got := readPacket(); !bytes.Equal(got, pending) {
		t.Fatal("DNS timeout did not release the original packet")
	}
}

func (n *blockedWintun) BatchSize() int { return 1 }
func (n *blockedWintun) Read(_ [][]byte, _ []int, _ int) (int, error) {
	<-n.done
	return 0, io.ErrClosedPipe
}
func (n *blockedWintun) Close() error {
	close(n.done)
	return nil
}

func TestDNSWrapperIsScopedAndClosesWhileReadWaits(t *testing.T) {
	const ordinary = "[Interface]\nDNS = 192.0.2.53\n"
	native := &blockedWintun{done: make(chan struct{})}
	if withChatGPTDNS(native, ordinary, nil) != native {
		t.Fatal("ordinary VPN was wrapped")
	}
	if chatGPTResolver("# AWG-ChatGPT-DNS: 127.0.0.1").IsValid() {
		t.Fatal("accepted a local resolver")
	}
	if addr := chatGPTResolver("# AWG-ChatGPT-DNS: 192.0.2.53"); addr != netip.MustParseAddr("192.0.2.53") {
		t.Fatal("IPv4 tunnel resolver marker was not decoded")
	}
	ctx, cancel := context.WithCancel(context.Background())
	device := &chatGPTTunnel{
		Device: native, ctx: ctx, cancel: cancel, ticker: time.NewTicker(time.Hour),
		packets: make(chan tunRead), redirect: &redirector{},
	}
	device.pump.Add(1)
	go device.readNative()
	read := make(chan error, 1)
	go func() {
		_, err := device.Read([][]byte{make([]byte, 2048)}, []int{0}, 16)
		read <- err
	}()
	if err := device.Close(); err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-read:
		if err != io.ErrClosedPipe {
			t.Fatalf("reader survived shutdown: %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("reader did not unblock during shutdown")
	}
}
