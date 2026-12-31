package probe

import (
	"context"
	"errors"
	"net"
	"net/netip"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func startTestTCPListener(t *testing.T) (net.Listener, int) {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen tcp: %v", err)
	}
	t.Cleanup(func() { _ = ln.Close() })
	go func() {
		for {
			conn, err := ln.Accept()
			if err != nil {
				return
			}
			_ = conn.Close()
		}
	}()
	return ln, ln.Addr().(*net.TCPAddr).Port
}

func freeClosedPort(t *testing.T) int {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen temp tcp: %v", err)
	}
	port := ln.Addr().(*net.TCPAddr).Port
	_ = ln.Close()
	return port
}

func TestBatchTCPingSuccessAndClosedPort(t *testing.T) {
	_, openPort := startTestTCPListener(t)
	closedPort := freeClosedPort(t)

	var publishedMu sync.Mutex
	var published []*TCPingResult

	targets := []TCPingTarget{
		{Tag: "ok-1", Address: "127.0.0.1", Port: openPort},
		{Tag: "bad-port", Address: "127.0.0.1", Port: 0},
		{Tag: "empty-host", Address: "", Port: openPort},
		{Tag: "closed", Address: "127.0.0.1", Port: closedPort},
	}

	results := BatchTCPingTo(context.Background(), targets, nil, nil, 4, 2*time.Second, func(r *TCPingResult) {
		publishedMu.Lock()
		published = append(published, r)
		publishedMu.Unlock()
	})

	if len(results) != len(targets) {
		t.Fatalf("expected %d results, got %d", len(targets), len(results))
	}
	for i, target := range targets {
		if results[i].Tag != target.Tag {
			t.Errorf("result[%d].Tag = %q, want %q", i, results[i].Tag, target.Tag)
		}
	}

	if results[0].Error != nil {
		t.Fatalf("expected ok-1 to succeed, got error: %v", results[0].Error)
	}
	if results[0].Duration < time.Millisecond {
		t.Errorf("expected ok-1 duration >= 1ms, got %v", results[0].Duration)
	}
	if results[1].Error == nil {
		t.Errorf("expected bad-port to fail")
	}
	if results[2].Error == nil {
		t.Errorf("expected empty-host to fail")
	}
	if results[3].Error == nil {
		t.Errorf("expected closed port to fail")
	}
	if len(published) != len(targets) {
		t.Errorf("expected %d published results, got %d", len(targets), len(published))
	}
}

func TestBatchTCPingDomainDeduplicationAndExcludesDNSTime(t *testing.T) {
	_, openPort := startTestTCPListener(t)

	var resolveCalls atomic.Int32
	resolver := func(ctx context.Context, domains []string) (map[string][]netip.Addr, map[string]error, error) {
		resolveCalls.Add(1)
		if len(domains) != 2 {
			t.Errorf("expected 2 unique domains, got %v", domains)
		}
		// Simulate slow DNS lookup; TCPing latency must not include this delay.
		time.Sleep(120 * time.Millisecond)
		return map[string][]netip.Addr{
				"good.example": {netip.MustParseAddr("127.0.0.1")},
			}, map[string]error{
				"bad.example": errors.New("nxdomain"),
			}, nil
	}

	targets := []TCPingTarget{
		{Tag: "d1", Address: "good.example", Port: openPort},
		{Tag: "d2", Address: "GOOD.EXAMPLE", Port: openPort},
		{Tag: "d3", Address: "bad.example", Port: openPort},
		{Tag: "ip1", Address: "127.0.0.1", Port: openPort},
	}

	results := BatchTCPingTo(context.Background(), targets, resolver, nil, 4, 2*time.Second, nil)

	if calls := resolveCalls.Load(); calls != 1 {
		t.Fatalf("expected 1 deduplicated resolver call, got %d", calls)
	}
	for _, idx := range []int{0, 1, 3} {
		if results[idx].Error != nil {
			t.Errorf("target %s failed unexpectedly: %v", results[idx].Tag, results[idx].Error)
		}
		if results[idx].Duration >= 100*time.Millisecond {
			t.Errorf("target %s duration %v looks like it included simulated DNS delay", results[idx].Tag, results[idx].Duration)
		}
	}
	if results[2].Error == nil {
		t.Errorf("expected bad.example to fail with resolver error")
	}
}

func TestBatchTCPingCancellationDoesNotPublishAborted(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()

	var published atomic.Int32
	targets := []TCPingTarget{
		{Tag: "t1", Address: "127.0.0.1", Port: 443},
		{Tag: "t2", Address: "example.com", Port: 443},
	}

	results := BatchTCPingTo(ctx, targets, nil, nil, 2, time.Second, func(*TCPingResult) {
		published.Add(1)
	})

	if len(results) != 2 {
		t.Fatalf("expected 2 results, got %d", len(results))
	}
	for _, r := range results {
		if !errors.Is(r.Error, ErrTestAborted) {
			t.Errorf("tag %s: got error %v, want ErrTestAborted", r.Tag, r.Error)
		}
	}
	if published.Load() != 0 {
		t.Errorf("expected 0 published results on canceled context, got %d", published.Load())
	}
}

func TestTCPingResultInconclusiveOnOutage(t *testing.T) {
	now := time.Now()
	outage := &Outage{downAt: now.Add(-100 * time.Millisecond)}

	failed := &TCPingResult{
		Tag:      "p1",
		Error:    errors.New("network unreachable"),
		Started:  now.Add(-50 * time.Millisecond),
		Finished: now,
	}
	if !failed.Inconclusive(outage) {
		t.Errorf("expected failed result overlapping outage to be inconclusive")
	}

	aborted := &TCPingResult{
		Tag:      "p2",
		Error:    ErrTestAborted,
		Started:  now.Add(-50 * time.Millisecond),
		Finished: now,
	}
	if aborted.Inconclusive(outage) {
		t.Errorf("expected aborted result not to be marked inconclusive")
	}

	okRes := &TCPingResult{
		Tag:      "p3",
		Duration: 15 * time.Millisecond,
		Started:  now.Add(-50 * time.Millisecond),
		Finished: now,
	}
	if okRes.Inconclusive(outage) {
		t.Errorf("expected successful result not to be marked inconclusive")
	}
}

func TestOrderTCPingCandidatesInterleavesFamilies(t *testing.T) {
	addrs := []netip.Addr{
		netip.MustParseAddr("1.1.1.1"),
		netip.MustParseAddr("1.0.0.1"),
		netip.MustParseAddr("2606:4700:4700::1111"),
		netip.MustParseAddr("2606:4700:4700::1001"),
		netip.MustParseAddr("1.1.1.1"),
	}
	ordered := orderTCPingCandidates(addrs)
	if len(ordered) != tcpingMaxResolvedIPs {
		t.Fatalf("expected %d candidates, got %d: %v", tcpingMaxResolvedIPs, len(ordered), ordered)
	}
	if !ordered[0].Is4() || !ordered[1].Is6() || !ordered[2].Is4() || !ordered[3].Is6() {
		t.Errorf("expected interleaved IPv4/IPv6 order, got %v", ordered)
	}
}
