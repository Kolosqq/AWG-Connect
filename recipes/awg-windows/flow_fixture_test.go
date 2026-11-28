package main

import (
	"bytes"
	"encoding/binary"
	"net/netip"
	"testing"
)

const padding = 16

type packetQueue struct {
	read  [][]byte
	write [][]byte
}

func (q *packetQueue) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	for i, packet := range q.read {
		sizes[i] = copy(bufs[i][offset:], packet)
	}
	return len(q.read), nil
}

func (q *packetQueue) Write(bufs [][]byte, offset int) (int, error) {
	for _, buffer := range bufs {
		q.write = append(q.write, bytes.Clone(buffer[offset:]))
	}
	return len(bufs), nil
}

func tcpPacket(from, to netip.AddrPort, flags byte, payload []byte) []byte {
	data := make([]byte, 40+len(payload))
	data[0], data[8], data[9] = 0x45, 64, 6
	binary.BigEndian.PutUint16(data[2:4], uint16(len(data)))
	src, dst := from.Addr().As4(), to.Addr().As4()
	copy(data[12:16], src[:])
	copy(data[16:20], dst[:])
	binary.BigEndian.PutUint16(data[20:22], from.Port())
	binary.BigEndian.PutUint16(data[22:24], to.Port())
	data[32], data[33] = 0x50, flags
	copy(data[40:], payload)
	updateChecksums(data[:20], data[20:])
	return data
}

func verifyPacket(t *testing.T, packet, expected []byte) {
	t.Helper()
	if !bytes.Equal(packet, expected) {
		t.Fatal("forwarded packet differs from expected packet")
	}
	if checksum(words(packet[:20])) != 0 ||
		checksum(words(packet[12:20])+6+uint32(len(packet)-20)+words(packet[20:])) != 0 {
		t.Fatal("invalid IPv4 or TCP checksum")
	}
}
