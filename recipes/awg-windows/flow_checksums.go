package main

import (
	"encoding/binary"
	"net/netip"
)

type Flow struct{ Local, Peer netip.AddrPort }

type Packets interface {
	Read(bufs [][]byte, sizes []int, offset int) (int, error)
	Write(bufs [][]byte, offset int) (int, error)
}

func words(bytes []byte) uint32 {
	var sum uint32
	for len(bytes) >= 2 {
		sum += uint32(binary.BigEndian.Uint16(bytes))
		bytes = bytes[2:]
	}
	if len(bytes) != 0 {
		sum += uint32(bytes[0]) << 8
	}
	return sum
}

func checksum(sum uint32) uint16 {
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + sum>>16
	}
	return ^uint16(sum)
}

func updateChecksums(ip, tcp []byte) {
	binary.BigEndian.PutUint16(ip[10:12], 0)
	binary.BigEndian.PutUint16(ip[10:12], checksum(words(ip)))
	binary.BigEndian.PutUint16(tcp[16:18], 0)
	binary.BigEndian.PutUint16(tcp[16:18], checksum(words(ip[12:20])+6+uint32(len(tcp))+words(tcp)))
}
