package main

import (
	"io"
	"sync"
	"sync/atomic"
)

// The prototype injects a single DNS query into the same packet stream WireGuard
// reads from. The harness owns the query's reserved UDP port until its teardown.
type routedDevice struct {
	Packets
	dns      dnsRequest
	policy   *endpointPolicy
	redirect *redirector

	once    sync.Once
	stop    sync.Once
	pending atomic.Bool
	closed  chan struct{}
}

func (p *routedDevice) Read(bufs [][]byte, sizes []int, offset int) (int, error) {
	select {
	case <-p.closed:
		return 0, io.ErrClosedPipe
	default:
	}
	var query []byte
	var queryErr error
	p.once.Do(func() { query, queryErr = p.dns.packet() })
	if queryErr != nil {
		return 0, queryErr
	}
	if len(query) != 0 {
		if len(bufs) == 0 || len(sizes) == 0 || offset < 0 || offset > len(bufs[0]) ||
			len(query) > len(bufs[0])-offset {
			return 0, io.ErrShortBuffer
		}
		sizes[0] = copy(bufs[0][offset:], query)
		p.pending.Store(true)
		return 1, nil
	}
	count, err := p.Packets.Read(bufs, sizes, offset)
	for i := 0; i < count; i++ {
		p.redirect.translate(bufs[i][offset:offset+sizes[i]], false)
	}
	return count, err
}

func (p *routedDevice) Write(bufs [][]byte, offset int) (int, error) {
	select {
	case <-p.closed:
		return 0, io.ErrClosedPipe
	default:
	}
	for i, buf := range bufs {
		if p.pending.Load() {
			if _, ok := p.policy.acceptDNS(p.dns, buf[offset:]); ok {
				p.pending.Store(false)
				continue
			}
		}
		p.redirect.translate(buf[offset:], true)
		if _, err := p.Packets.Write(bufs[i:i+1], offset); err != nil {
			return i, err
		}
	}
	return len(bufs), nil
}

func (p *routedDevice) close() {
	p.stop.Do(func() {
		close(p.closed)
		p.redirect.close()
	})
}
