package probe

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net"
	"net/http"
	"runtime/debug"
	"slices"
	"sync"
	"time"

	"github.com/Mahdi-zarei/speedtest-go/speedtest"
	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/protocol/masque"
	"github.com/sagernet/sing/common/metadata"
	"github.com/sagernet/sing/service"
)

// What a probe needs from an instance; *boxmain.Box and core/mobile's box handle both satisfy it.
type Box interface {
	Context() context.Context
	Outbound() adapter.OutboundManager
}

const FetchServersTimeout = 8 * time.Second
const MaxConcurrentTests = 100

const TunnelStartupTimeout = 5 * time.Second

// Bounds the wait for a tunnel that refuses dials until its handshake completes.
const TunnelHandshakeTimeout = 10 * time.Second

// The GUI matches on this text, so the wording is part of the contract.
var ErrTestAborted = errors.New("test aborted")

type testSession struct {
	mu     sync.Mutex
	ctx    context.Context
	cancel context.CancelFunc
}

var session testSession

func (s *testSession) current() context.Context {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.ctx == nil {
		s.ctx, s.cancel = context.WithCancel(context.Background())
	}
	return s.ctx
}

func (s *testSession) cancelAndRearm() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.cancel != nil {
		s.cancel()
	}
	s.ctx, s.cancel = context.WithCancel(context.Background())
}

func TestContext() context.Context { return session.current() }

func CancelTests() { session.cancelAndRearm() }

// Drains on read: each result is handed to the GUI exactly once.
type resultBuffer[T any] struct {
	results []*T
	mu      sync.Mutex
}

func (b *resultBuffer[T]) AddResult(result *T) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.results = append(b.results, result)
}

func (b *resultBuffer[T]) Results() []*T {
	b.mu.Lock()
	defer b.mu.Unlock()
	res := b.results
	b.results = nil
	return res
}

// For tests that run side by side: what accept refuses stays for the test it belongs to.
func (b *resultBuffer[T]) Take(accept func(*T) bool) []*T {
	b.mu.Lock()
	defer b.mu.Unlock()
	var taken []*T
	b.results = slices.DeleteFunc(b.results, func(result *T) bool {
		if !accept(result) {
			return false
		}
		taken = append(taken, result)
		return true
	})
	return taken
}

// Anything left buffered is drained by the next test, whose tags repeat ours.
func (b *resultBuffer[T]) Reclaim(owned []*T) {
	if len(owned) == 0 {
		return
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if len(b.results) == 0 {
		return
	}
	drop := make(map[*T]struct{}, len(owned))
	for _, r := range owned {
		drop[r] = struct{}{}
	}
	kept := b.results[:0]
	for _, r := range b.results {
		if _, ours := drop[r]; !ours {
			kept = append(kept, r)
		}
	}
	b.results = kept
}

type batchProbe[T any] struct {
	timeout time.Duration
	// Nothing went through the tags yet, so a first request also pays for the start of a tunnel.
	cold    bool
	run     func(ctx context.Context, tag string, via *route) *T
	fail    func(tag string, err error, started time.Time) *T
	failure func(*T) *error
	publish func(*T)
}

// What a probe dials through. runBatch opens it, so no kind of test can skip the tunnel wait or the startup allowance.
type route struct {
	dial  func(ctx context.Context, network, address string) (net.Conn, error)
	close func()
	// The first request can still have to wait for a tunnel to start.
	first, regular time.Duration
	started        time.Time
}

func normalizeConcurrency(maxConcurrency int) int {
	if maxConcurrency <= 0 || maxConcurrency >= 500 {
		return MaxConcurrentTests
	}
	return maxConcurrency
}

// One result per tag, in the order given. Cancelling ctx aborts the tags that have no result yet.
func runBatch[T any](ctx context.Context, i Box, outboundTags []string, maxConcurrency int, probe batchProbe[T]) []*T {
	outbounds := service.FromContext[adapter.OutboundManager](i.Context())
	xrayFailures := service.FromContext[XrayFailures](i.Context())
	probeTag := func(tag string) (res *T) {
		started := time.Now()
		// Out of reach of the dispatcher's recover. Dials and reads run on goroutines of net/http, where a panic still ends the core.
		defer func() {
			if recovered := recover(); recovered != nil {
				log.Printf("panic in a test: %v\n%s", recovered, debug.Stack())
				res = probe.fail(tag, fmt.Errorf("test panicked: %v", recovered), started)
			}
		}()
		outbound, found := outbounds.Outbound(tag)
		if !found {
			return probe.fail(tag, fmt.Errorf("no outbound with tag %s found", tag), started)
		}
		if err := xrayFailures[tag]; err != nil {
			return probe.fail(tag, err, started)
		}
		if err := awaitTunnels(ctx, i, tag); err != nil {
			return probe.fail(tag, err, started)
		}
		via := openRoute(ctx, i, tag, outbound)
		defer via.close()
		via.started = started
		via.first, via.regular = requestTimeouts(i, tag, probe.cold, probe.timeout)
		return probe.run(ctx, tag, via)
	}
	resMap := make(map[string]*T, len(outboundTags))
	var resAccess sync.Mutex
	limiter := make(chan struct{}, normalizeConcurrency(maxConcurrency))

	store := func(tag string, res *T) {
		resAccess.Lock()
		resMap[tag] = res
		resAccess.Unlock()
	}

	wg := &sync.WaitGroup{}
	wg.Add(len(outboundTags))
	for _, tag := range outboundTags {
		select {
		case <-ctx.Done():
		case limiter <- struct{}{}:
		}
		// Checked after the wait: a stop can come while the tag waits for its turn.
		if ctx.Err() != nil {
			// Not published: an aborted tag is not a measurement.
			store(tag, probe.fail(tag, ErrTestAborted, time.Now()))
			wg.Done()
			continue
		}

		time.Sleep(2 * time.Millisecond) // don't spawn goroutines too quickly
		go func(t string) {
			defer wg.Done()
			defer func() { <-limiter }()
			res := probeTag(t)
			// A stop breaks the running dials too, with an error of their own.
			aborted := ctx.Err() != nil && *probe.failure(res) != nil
			if aborted {
				*probe.failure(res) = ErrTestAborted
			}
			store(t, res)
			if !aborted {
				probe.publish(res)
			}
		}(tag)
	}

	wg.Wait()

	res := make([]*T, 0, len(outboundTags))
	for _, tag := range outboundTags {
		r, ok := resMap[tag]
		if !ok || r == nil {
			r = probe.fail(tag, errors.New("no result"), time.Now())
		}
		res = append(res, r)
	}
	return res
}

// Remembers every conn a probe dials, so the closer can tear them down rather than leave them to a
// transport that outlives the box they were dialed through.
type probeDialer struct {
	dial   func(ctx context.Context, network, address string) (net.Conn, error)
	access sync.Mutex
	conns  []net.Conn
	closed bool
}

func (d *probeDialer) DialContext(ctx context.Context, network, address string) (net.Conn, error) {
	d.access.Lock()
	closed := d.closed
	d.access.Unlock()
	if closed {
		return nil, net.ErrClosed
	}
	conn, err := d.dial(ctx, network, address)
	if err != nil {
		return nil, err
	}
	// The closer can land mid-dial; that conn is ours to close, not to hand out.
	d.access.Lock()
	if d.closed {
		d.access.Unlock()
		_ = conn.Close()
		return nil, net.ErrClosed
	}
	d.conns = append(d.conns, conn)
	d.access.Unlock()
	return conn, nil
}

// A proxied conn's Close can block on its own teardown handshake, so it never runs on the caller.
func (d *probeDialer) Close() {
	d.access.Lock()
	conns := d.conns
	d.conns = nil
	d.closed = true
	d.access.Unlock()
	for _, conn := range conns {
		go func(conn net.Conn) { _ = conn.Close() }(conn)
	}
}

type liveInstanceKey struct{}

// Marks a batch run on the live instance, whose own DNS already reaches names through its tunnel, cached.
func LiveInstance(ctx context.Context) context.Context {
	return context.WithValue(ctx, liveInstanceKey{}, true)
}

// Dials carry a child of the batch context, not the per-request one, so cancelling the batch tears
// them down -- and so does closing the route, leaving none inside the outbound once the probe returns.
func openRoute(ctx context.Context, i Box, tag string, outbound adapter.Outbound) *route {
	dialCtx, cancelDials := context.WithCancel(ctx)
	dial := func(_ context.Context, network, addr string) (net.Conn, error) {
		return outbound.DialContext(dialCtx, "tcp", metadata.ParseSocksaddr(addr))
	}
	if endpoints := service.FromContext[adapter.EndpointManager](i.Context()); endpoints != nil && ctx.Value(liveInstanceKey{}) == nil {
		if _, isEndpoint := endpoints.Get(tag); isEndpoint {
			dial = tunnelResolvingDial(dialCtx, outbound)
		}
	}
	dialer := &probeDialer{dial: dial}
	return &route{dial: dialer.DialContext, close: func() {
		cancelDials()
		dialer.Close()
	}}
}

// The route closes first: the transport would run a Close that blocks on this goroutine.
func (r *route) httpClient() (*http.Client, func()) {
	transport := &http.Transport{DialContext: r.dial}
	return &http.Client{Transport: transport}, func() {
		r.close()
		transport.CloseIdleConnections()
	}
}

func walkChain(i Box, tag string, visit func(tag string, outbound adapter.Outbound)) {
	outbounds := i.Outbound()
	visited := make(map[string]bool)
	pending := []string{tag}
	for len(pending) > 0 {
		tag = pending[len(pending)-1]
		pending = pending[:len(pending)-1]
		if visited[tag] {
			continue
		}
		visited[tag] = true
		outbound, found := outbounds.Outbound(tag)
		if !found {
			continue
		}
		visit(tag, outbound)
		pending = append(pending, nextHops(outbound)...)
	}
}

// A group dials through the member it has selected, not through all of them.
func nextHops(outbound adapter.Outbound) []string {
	hops := outbound.Dependencies()
	group, isGroup := outbound.(adapter.OutboundGroup)
	if !isGroup {
		return hops
	}
	selected := group.Selected("tcp")
	if selected == nil {
		return hops
	}
	members := group.All()
	return slices.DeleteFunc(slices.Clone(hops), func(tag string) bool {
		return tag != selected.Tag() && slices.Contains(members, tag)
	})
}

// Endpoint membership, not a type assertion: plain outbounds such as direct also satisfy adapter.Endpoint.
func tunnelEndpoints(i Box, tag string) []adapter.Endpoint {
	endpoints := service.FromContext[adapter.EndpointManager](i.Context())
	var tunnels []adapter.Endpoint
	walkChain(i, tag, func(tag string, _ adapter.Outbound) {
		if endpoint, isEndpoint := endpoints.Get(tag); isEndpoint {
			tunnels = append(tunnels, endpoint)
		}
	})
	return tunnels
}

type tunnelHandshake struct {
	updated  func() <-chan struct{}
	snapshot func() (state string, failure string)
	wait     func(ctx context.Context) error
}

// VPN endpoints and MASQUE IP refuse dials until their handshake completes; other tunnels and on-demand ones hold them.
func handshakeOf(endpoint adapter.Endpoint) *tunnelHandshake {
	if onDemand, ok := endpoint.(adapter.OnDemandEndpoint); ok && onDemand.OnDemand() {
		return nil
	}
	switch typed := endpoint.(type) {
	case *masque.ClientEndpoint:
		return &tunnelHandshake{wait: typed.WaitReady}
	case adapter.VPNEndpoint:
		return &tunnelHandshake{
			updated: typed.StatusUpdated,
			snapshot: func() (string, string) {
				status := typed.VPNStatus()
				// IKEv2 and SSTP keep retrying through failed attempts; the last one explains a timeout.
				if status.Error == "" {
					return status.State(), status.LastError
				}
				return status.State(), status.Error
			},
		}
	}
	return nil
}

func (h *tunnelHandshake) await(ctx context.Context) error {
	if h.wait != nil {
		if err := h.wait(ctx); err != nil {
			return fmt.Errorf("handshake: %w", err)
		}
		return nil
	}
	for {
		// Subscribed before the snapshot, so a change in between still wakes us.
		updated := h.updated()
		state, failure := h.snapshot()
		switch state {
		case adapter.VPNStateConnected:
			return nil
		case adapter.VPNStateError:
			return errors.New(failure)
		case adapter.VPNStateAuthPending:
			return errors.New("waiting for authentication")
		}
		select {
		case <-updated:
		case <-ctx.Done():
			if failure != "" {
				return fmt.Errorf("handshake: %w: %s", ctx.Err(), failure)
			}
			return fmt.Errorf("handshake: %w", ctx.Err())
		}
	}
}

func awaitTunnels(ctx context.Context, i Box, tag string) error {
	ctx, cancel := context.WithTimeout(ctx, TunnelHandshakeTimeout)
	defer cancel()
	for _, endpoint := range tunnelEndpoints(i, tag) {
		handshake := handshakeOf(endpoint)
		if handshake == nil {
			continue
		}
		if err := handshake.await(ctx); err != nil {
			return fmt.Errorf("%s: %w", endpoint.Type(), err)
		}
	}
	return nil
}

// A DNS tunnel opens its session on the first dial whether or not the request is a warm-up.
func requestTimeouts(i Box, tag string, cold bool, timeout time.Duration) (first, regular time.Duration) {
	regular, startup := routeProbeTimeout(i, tag, timeout)
	first = regular + startup
	if !cold {
		return first, regular
	}
	for _, endpoint := range tunnelEndpoints(i, tag) {
		// An awaited tunnel is already up; only the others can still be holding the first dial.
		if handshakeOf(endpoint) == nil {
			return first + TunnelStartupTimeout, regular
		}
	}
	return first, regular
}

func getSpeedtestServer(ctx context.Context, via *route) (*speedtest.Server, func(), error) {
	// speedtest.New builds its own transport and writes it back here; the servers it returns keep using it.
	userConfig := &speedtest.UserConfig{
		DialContextFunc: via.dial,
		PingMode:        speedtest.HTTP,
		MaxConnections:  8,
	}
	clt := speedtest.New(speedtest.WithUserConfig(userConfig))
	closeClient := func() {
		via.close()
		if userConfig.T != nil {
			userConfig.T.CloseIdleConnections()
		}
	}
	fetchCtx, cancel := context.WithTimeout(ctx, via.first)
	defer cancel()
	srv, err := clt.FetchServerListContext(fetchCtx)
	if err != nil {
		closeClient()
		return nil, nil, err
	}
	srv, err = srv.FindServer(nil)
	if err != nil {
		closeClient()
		return nil, nil, err
	}

	if srv.Len() == 0 {
		closeClient()
		return nil, nil, errors.New("no server found for speedTest")
	}

	return srv[0], closeClient, nil
}
