package main

import (
	"net/netip"
	"testing"
	"time"

	"golang.org/x/net/dns/dnsmessage"
)

func TestDNSTransactionStaysInsideTunnel(t *testing.T) {
	query := dnsRequest{
		id:       0x2345,
		local:    netip.MustParseAddrPort("192.0.2.30:59000"),
		resolver: netip.MustParseAddrPort("192.0.2.53:53"),
	}
	packet, err := query.packet()
	if err != nil {
		t.Fatal(err)
	}
	if checksum(words(packet[:20])) != 0 ||
		checksum(words(packet[12:20])+17+uint32(len(packet)-20)+words(packet[20:])) != 0 {
		t.Fatal("invalid tunnel DNS request checksum")
	}
	var request dnsmessage.Message
	if err := request.Unpack(packet[28:]); err != nil || len(request.Questions) != 1 ||
		request.Questions[0].Name != chatGPTHost {
		t.Fatal("query did not request the expected hostname")
	}
	alias := dnsmessage.MustNewName("fixture.example.")
	unrelated := dnsmessage.MustNewName("other.example.")
	goodIP := [4]byte{203, 0, 113, 10}
	request.Response = true
	request.Answers = []dnsmessage.Resource{
		{
			Header: dnsmessage.ResourceHeader{Name: chatGPTHost, Class: dnsmessage.ClassINET, TTL: 32},
			Body:   &dnsmessage.CNAMEResource{CNAME: alias},
		},
		{
			Header: dnsmessage.ResourceHeader{Name: alias, Class: dnsmessage.ClassINET, TTL: 60},
			Body:   &dnsmessage.AResource{A: goodIP},
		},
		{
			Header: dnsmessage.ResourceHeader{Name: unrelated, Class: dnsmessage.ClassINET, TTL: 10},
			Body:   &dnsmessage.AResource{A: [4]byte{203, 0, 113, 77}},
		},
	}
	payload, err := request.Pack()
	if err != nil {
		t.Fatal(err)
	}
	answer := udp4Packet(query.resolver, query.local, payload)
	ips, ttl, ok := query.reply(answer)
	if !ok || len(ips) != 1 || ips[0] != netip.AddrFrom4(goodIP) || ttl != 32*time.Second {
		t.Fatalf("unexpected DNS response: accepted=%t records=%d ttl=%s", ok, len(ips), ttl)
	}
	wrongSource := udp4Packet(netip.MustParseAddrPort("192.0.2.54:53"), query.local, payload)
	if _, _, ok := query.reply(wrongSource); ok {
		t.Fatal("unconfigured resolver supplied a result")
	}
	wrongQuery := query
	wrongQuery.id++
	if _, _, ok := wrongQuery.reply(answer); ok {
		t.Fatal("incorrect transaction supplied a result")
	}
	if _, _, ok := query.reply(answer[:len(answer)-1]); ok {
		t.Fatal("truncated packet supplied a result")
	}

	current := time.Now()
	original := netip.MustParseAddrPort("198.51.100.31:443")
	owner := netip.MustParseAddrPort("192.0.2.30:57000")
	control := netip.MustParseAddrPort("192.0.2.30:57001")
	policy := &endpointPolicy{
		originals: []netip.Addr{original.Addr()},
		now:       func() time.Time { return current },
	}
	reservation := &testLease{port: 60000}
	r := &redirector{
		selectPeer: func(flow Flow) (netip.Addr, bool) {
			if flow.Local != owner {
				return netip.Addr{}, false
			}
			peer, _ := policy.replacement(flow)
			return peer, false
		},
		reserve: func(netip.Addr) (portLease, error) { return reservation, nil },
	}
	syn := tcpPacket(owner, original, 2, nil)
	controlSYN := tcpPacket(control, original, 2, nil)
	queue := &packetQueue{read: [][]byte{syn, controlSYN}}
	device := &routedDevice{Packets: queue, dns: query, policy: policy, redirect: r, closed: make(chan struct{})}
	defer device.close()
	buffers := [][]byte{make([]byte, 1024), make([]byte, 1024)}
	sizes := make([]int, len(buffers))
	if count, err := device.Read(buffers, sizes, padding); err != nil || count != 1 || sizes[0] != len(packet) {
		t.Fatalf("DNS query did not enter tunnel device: %d %v", count, err)
	}
	wrongBuffer := append(make([]byte, padding), wrongSource...)
	answerBuffer := append(make([]byte, padding), answer...)
	if n, err := device.Write([][]byte{wrongBuffer, answerBuffer}, padding); err != nil || n != 2 ||
		len(queue.write) != 1 || len(queue.write[0]) != len(wrongSource) {
		t.Fatal("DNS interception consumed the wrong packet or passed the trusted reply to Windows")
	}
	if count, err := device.Read(buffers, sizes, padding); err != nil || count != 2 {
		t.Fatalf("expected two application packets: %d %v", count, err)
	}
	verifyPacket(t, buffers[0][padding:padding+sizes[0]], tcpPacket(
		netip.AddrPortFrom(owner.Addr(), reservation.Port()),
		netip.AddrPortFrom(netip.AddrFrom4(goodIP), 443), 2, nil))
	verifyPacket(t, buffers[1][padding:padding+sizes[1]], controlSYN)
	current = current.Add(32 * time.Second)
	if peer, status := policy.replacement(Flow{owner, original}); peer.IsValid() || status != noTunnelDNS {
		t.Fatal("expired DNS reply can start a new redirect")
	}
	if !r.translate(tcpPacket(owner, original, 0x18, []byte("TLS data")), false) {
		t.Fatal("expiry affected the established TCP flow")
	}
}
