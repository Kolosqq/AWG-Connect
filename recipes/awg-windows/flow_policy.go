package main

import (
	"net/netip"
	"slices"
	"sync"
	"time"
)

type endpointPolicy struct {
	owner func(Flow) bool
	now   func() time.Time

	mu         sync.RWMutex
	originals  []netip.Addr
	resolved   []netip.Addr
	validUntil time.Time
}

func (p *endpointPolicy) acceptDNS(request dnsRequest, packet []byte) bool {
	addrs, ttl, ok := request.reply(packet)
	if !ok {
		return false
	}
	p.mu.Lock()
	p.resolved = addrs
	p.validUntil = p.now().Add(ttl)
	p.mu.Unlock()
	return true
}

func (p *endpointPolicy) selectedPeer(flow Flow) netip.Addr {
	p.mu.RLock()
	var peer netip.Addr
	if slices.Contains(p.originals, flow.Peer.Addr()) && p.now().Before(p.validUntil) &&
		len(p.resolved) != 0 && !slices.Contains(p.resolved, flow.Peer.Addr()) {
		peer = p.resolved[0]
	}
	p.mu.RUnlock()
	if !peer.IsValid() || !p.owner(flow) {
		return netip.Addr{}
	}
	return peer
}
