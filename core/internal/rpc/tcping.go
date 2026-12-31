package rpc

import (
	"context"
	"net"
	"net/netip"
	"sync"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/netmon"
	"ThroneCore/internal/probe"
	"ThroneCore/internal/resolve"

	"github.com/sagernet/sing/common/control"
)

const (
	tcpingFallbackLookupTimeout     = 5 * time.Second
	tcpingFallbackLookupConcurrency = 16
)

func (s *server) TCPing(ctx context.Context, in *gen.TCPingReq) (*gen.TCPingResp, error) {
	// Taken before egress/DNS setup so StopTest cancels this call cleanly.
	testCtx := probe.TestContext()

	controlFunc, err := (scanEgress{}).Control()
	if err != nil {
		return nil, err
	}

	outage, stopWatch := probe.WatchOutage(netmon.Monitor())
	defer stopWatch()

	targets := make([]probe.TCPingTarget, 0, len(in.GetTargets()))
	for _, t := range in.GetTargets() {
		targets = append(targets, probe.TCPingTarget{
			Tag:     t.GetTag(),
			Address: t.GetAddress(),
			Port:    int(t.GetPort()),
		})
	}

	config := in.GetConfig()
	resolver := func(resolveCtx context.Context, domains []string) (map[string][]netip.Addr, map[string]error, error) {
		return resolveTCPingDomains(resolveCtx, config, controlFunc, domains)
	}

	timeout := time.Duration(in.GetTestTimeoutMs()) * time.Millisecond
	results := probe.BatchTCPing(testCtx, targets, resolver, controlFunc, int(in.GetMaxConcurrency()), timeout)

	out := &gen.TCPingResp{
		Results: make([]*gen.TCPingResult, 0, len(results)),
	}
	for _, result := range results {
		mapped := tcpingResultToProto(result)
		mapped.Inconclusive = To(result.Inconclusive(outage))
		out.Results = append(out.Results, mapped)
	}
	return out, nil
}

func (s *server) QueryTCPing(ctx context.Context, in *gen.EmptyReq) (*gen.QueryTCPingResponse, error) {
	out := &gen.QueryTCPingResponse{}
	for _, result := range probe.TCPingReporter.Results() {
		out.Results = append(out.Results, tcpingResultToProto(result))
	}
	return out, nil
}

func tcpingResultToProto(result *probe.TCPingResult) *gen.TCPingResult {
	return &gen.TCPingResult{
		OutboundTag: To(result.Tag),
		LatencyMs:   To(int32(result.Duration.Milliseconds())),
		Error:       To(errorText(result.Error)),
	}
}

func resolveTCPingDomains(ctx context.Context, probeConfig string, controlFunc control.Func, domains []string) (map[string][]netip.Addr, map[string]error, error) {
	var running context.Context
	if box := currentBox(); box != nil {
		running = box.Context()
	}

	if running != nil || probeConfig != "" {
		resolved, err := resolve.Domains(running, func() (context.Context, func(), error) {
			if probeConfig == "" {
				return nil, nil, resolve.ErrNoDirectServer
			}
			env, err := prepareTestEnv(false, false, "", nil, probeConfig, nil, false, "")
			if err != nil {
				return nil, nil, err
			}
			return env.Box.Context(), env.Close, nil
		}, domains)
		if err == nil {
			addrs := make(map[string][]netip.Addr, len(resolved))
			errs := make(map[string]error)
			for _, r := range resolved {
				if r.Error != nil {
					errs[r.Domain] = r.Error
					continue
				}
				for _, s := range r.Addresses {
					if ip, parseErr := netip.ParseAddr(s); parseErr == nil {
						addrs[r.Domain] = append(addrs[r.Domain], ip.Unmap())
					}
				}
			}
			return addrs, errs, nil
		}
		if ctx.Err() != nil {
			return nil, nil, ctx.Err()
		}
	}

	// Fallback when neither a running box nor a probe config provides dns-direct.
	netResolver := &net.Resolver{
		PreferGo: true,
		Dial: func(dialCtx context.Context, network, address string) (net.Conn, error) {
			dialer := net.Dialer{Control: controlFunc}
			return dialer.DialContext(dialCtx, network, address)
		},
	}

	addrs := make(map[string][]netip.Addr, len(domains))
	errs := make(map[string]error)
	var mu sync.Mutex
	sem := make(chan struct{}, tcpingFallbackLookupConcurrency)
	var wg sync.WaitGroup

	for _, domain := range domains {
		wg.Add(1)
		go func(d string) {
			defer wg.Done()
			select {
			case sem <- struct{}{}:
				defer func() { <-sem }()
			case <-ctx.Done():
				return
			}
			lookupCtx, cancel := context.WithTimeout(ctx, tcpingFallbackLookupTimeout)
			defer cancel()
			ips, err := netResolver.LookupNetIP(lookupCtx, "ip", d)
			mu.Lock()
			defer mu.Unlock()
			if err != nil {
				errs[d] = err
				return
			}
			for _, ip := range ips {
				addrs[d] = append(addrs[d], ip.Unmap())
			}
		}(domain)
	}
	wg.Wait()
	return addrs, errs, nil
}
