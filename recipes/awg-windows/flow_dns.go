package main

import (
	"encoding/binary"
	"errors"
	"net/netip"
	"time"

	"golang.org/x/net/dns/dnsmessage"
)

type dnsRequest struct {
	id              uint16
	local, resolver netip.AddrPort
}

var chatGPTHost = dnsmessage.MustNewName("chatgpt.com.")

func (q dnsRequest) packet() ([]byte, error) {
	if !q.local.Addr().Is4() || !q.resolver.Addr().Is4() || q.local.Port() == 0 || q.resolver.Port() != 53 {
		return nil, errors.New("invalid DNS endpoints")
	}
	message := dnsmessage.Message{
		Header: dnsmessage.Header{ID: q.id, RecursionDesired: true},
		Questions: []dnsmessage.Question{
			{Name: chatGPTHost, Type: dnsmessage.TypeA, Class: dnsmessage.ClassINET},
		},
	}
	payload, err := message.Pack()
	if err != nil {
		return nil, err
	}
	return udp4Packet(q.local, q.resolver, payload), nil
}

func udp4Packet(source, destination netip.AddrPort, payload []byte) []byte {
	packet := make([]byte, 28+len(payload))
	packet[0], packet[8], packet[9] = 0x45, 64, 17
	binary.BigEndian.PutUint16(packet[2:4], uint16(len(packet)))
	a, b := source.Addr().As4(), destination.Addr().As4()
	copy(packet[12:16], a[:])
	copy(packet[16:20], b[:])
	binary.BigEndian.PutUint16(packet[20:22], source.Port())
	binary.BigEndian.PutUint16(packet[22:24], destination.Port())
	binary.BigEndian.PutUint16(packet[24:26], uint16(len(packet)-20))
	copy(packet[28:], payload)
	binary.BigEndian.PutUint16(packet[10:12], checksum(words(packet[:20])))
	udpChecksum := checksum(words(packet[12:20]) + 17 + uint32(len(packet)-20) + words(packet[20:]))
	if udpChecksum == 0 {
		udpChecksum = 0xffff
	}
	binary.BigEndian.PutUint16(packet[26:28], udpChecksum)
	return packet
}

func (q dnsRequest) reply(packet []byte) ([]netip.Addr, time.Duration, bool) {
	if !q.local.Addr().Is4() || !q.resolver.Addr().Is4() || len(packet) < 28 || packet[0] != 0x45 || packet[9] != 17 ||
		binary.BigEndian.Uint16(packet[6:8])&0x3fff != 0 ||
		[4]byte(packet[12:16]) != q.resolver.Addr().As4() || [4]byte(packet[16:20]) != q.local.Addr().As4() ||
		binary.BigEndian.Uint16(packet[20:22]) != q.resolver.Port() ||
		binary.BigEndian.Uint16(packet[22:24]) != q.local.Port() {
		return nil, 0, false
	}
	length := int(binary.BigEndian.Uint16(packet[24:26]))
	if length < 20 || len(packet) < 20+length || binary.BigEndian.Uint16(packet[2:4]) != uint16(20+length) {
		return nil, 0, false
	}
	var reply dnsmessage.Message
	if reply.Unpack(packet[28:20+length]) != nil || reply.ID != q.id || !reply.Response || reply.Truncated ||
		reply.RCode != dnsmessage.RCodeSuccess || len(reply.Questions) != 1 {
		return nil, 0, false
	}
	question := reply.Questions[0]
	if question.Name != chatGPTHost || question.Type != dnsmessage.TypeA || question.Class != dnsmessage.ClassINET {
		return nil, 0, false
	}
	host := chatGPTHost
	ttl := 5 * time.Minute
	for range 8 {
		var addresses []netip.Addr
		var alias dnsmessage.Name
		for _, record := range reply.Answers {
			if record.Header.Name != host || record.Header.Class != dnsmessage.ClassINET {
				continue
			}
			switch data := record.Body.(type) {
			case *dnsmessage.CNAMEResource:
				alias = data.CNAME
				ttl = min(ttl, time.Duration(record.Header.TTL)*time.Second)
			case *dnsmessage.AResource:
				ip := netip.AddrFrom4(data.A)
				if ip.IsGlobalUnicast() && !ip.IsPrivate() {
					addresses = append(addresses, ip)
					ttl = min(ttl, time.Duration(record.Header.TTL)*time.Second)
				}
			}
		}
		if alias.Length == 0 {
			return addresses, ttl, len(addresses) != 0
		}
		host = alias
	}
	return nil, 0, false
}
