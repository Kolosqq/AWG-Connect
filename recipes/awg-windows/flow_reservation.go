package main

import (
	"errors"
	"net/netip"
	"syscall"
)

// An exclusively bound Winsock socket reserves a source port without listening
// or opening an outbound connection. Only rewritten packets use this port.
type windowsPort struct {
	socket syscall.Handle
	port   uint16
}

func reserveWindowsPort(ip netip.Addr) (portLease, error) {
	return reserveBoundPort(ip, syscall.SOCK_STREAM, syscall.IPPROTO_TCP)
}

func reserveBoundPort(ip netip.Addr, kind, protocol int) (portLease, error) {
	if !ip.Is4() {
		return nil, errors.New("port reservation requires an IPv4 address")
	}
	socket, err := syscall.Socket(syscall.AF_INET, kind, protocol)
	if err != nil {
		return nil, err
	}
	const soExclusiveAddrUse = ^syscall.SO_REUSEADDR
	if err = syscall.SetsockoptInt(socket, syscall.SOL_SOCKET, soExclusiveAddrUse, 1); err != nil {
		syscall.Closesocket(socket)
		return nil, err
	}
	if err = syscall.Bind(socket, &syscall.SockaddrInet4{Addr: ip.As4()}); err != nil {
		syscall.Closesocket(socket)
		return nil, err
	}
	address, err := syscall.Getsockname(socket)
	if err != nil {
		syscall.Closesocket(socket)
		return nil, err
	}
	return &windowsPort{socket: socket, port: uint16(address.(*syscall.SockaddrInet4).Port)}, nil
}

func (p *windowsPort) Port() uint16 { return p.port }

func (p *windowsPort) Close() error { return syscall.Closesocket(p.socket) }
