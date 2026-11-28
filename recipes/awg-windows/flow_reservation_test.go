package main

import (
	"net"
	"net/netip"
	"os"
	"testing"
)

func TestExclusiveReservationDoesNotListen(t *testing.T) {
	address := os.Getenv("AWG_PROBE_RESERVATION_IPV4")
	if address == "" {
		address = "127.0.0.1"
	}
	ip := netip.MustParseAddr(address)
	port, err := reserveWindowsPort(ip)
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		if port != nil {
			_ = port.Close()
		}
	}()
	address = netip.AddrPortFrom(ip, port.Port()).String()
	listener, err := net.Listen("tcp4", address)
	if err == nil {
		listener.Close()
		t.Fatal("unrelated socket acquired the reserved port")
	}
	conn, err := net.Dial("tcp4", address)
	if err == nil {
		conn.Close()
		t.Fatal("reservation accepted a connection")
	}
	if err := port.Close(); err != nil {
		t.Fatal(err)
	}
	port = nil
	listener, err = net.Listen("tcp4", address)
	if err != nil {
		t.Fatal("released port cannot be reused:", err)
	}
	listener.Close()
}
