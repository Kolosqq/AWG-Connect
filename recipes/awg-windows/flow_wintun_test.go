package main

import (
	"context"
	"io"
	"net/netip"
	"testing"
	"time"

	"github.com/amnezia-vpn/amneziawg-go/v3/tun"
)

type blockedWintun struct {
	tun.Device
	done chan struct{}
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
