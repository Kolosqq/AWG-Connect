package main

import (
	"net/netip"
	"slices"
	"sync"
	"time"
)

type endpointPolicy struct {
	now func() time.Time

	mu         sync.RWMutex
	originals  []netip.Addr
	resolved   []netip.Addr
	validUntil time.Time
}

type endpointStatus int

const (
	noSystemDNS endpointStatus = iota
	systemDNSMismatch
	noTunnelDNS
	sameAddress
	replacementAvailable
	endpointStatusCount
)

func (p *endpointPolicy) acceptDNS(request dnsRequest, packet []byte) ([]netip.Addr, bool) {
	addrs, ttl, ok := request.reply(packet)
	if !ok {
		return nil, false
	}
	p.mu.Lock()
	if ttl > 0 {
		p.resolved = addrs
		p.validUntil = p.now().Add(ttl)
	}
	p.mu.Unlock()
	return addrs, true
}

func replacementFromAnswer(flow Flow, addresses []netip.Addr) netip.Addr {
	if len(addresses) == 0 || slices.Contains(addresses, flow.Peer.Addr()) {
		return netip.Addr{}
	}
	return addresses[0]
}

func (p *endpointPolicy) replacement(flow Flow) (netip.Addr, endpointStatus) {
	p.mu.RLock()
	defer p.mu.RUnlock()
	switch {
	case len(p.originals) == 0:
		return netip.Addr{}, noSystemDNS
	case !slices.Contains(p.originals, flow.Peer.Addr()):
		return netip.Addr{}, systemDNSMismatch
	case len(p.resolved) == 0 || !p.now().Before(p.validUntil):
		return netip.Addr{}, noTunnelDNS
	case slices.Contains(p.resolved, flow.Peer.Addr()):
		return netip.Addr{}, sameAddress
	default:
		return p.resolved[0], replacementAvailable
	}
}
