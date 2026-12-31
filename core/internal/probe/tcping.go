package probe

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net"
	"net/netip"
	"runtime/debug"
	"strings"
	"sync"
	"time"

	"github.com/sagernet/sing/common/control"
)

var TCPingReporter resultBuffer[TCPingResult]

const (
	TCPingTimeout         = 3 * time.Second
	tcpingFallbackDelay   = 300 * time.Millisecond
	tcpingMaxResolvedIPs  = 4
)

type TCPingTarget struct {
	Tag     string
	Address string
	Port    int
}

type TCPingResult struct {
	Tag      string
	Duration time.Duration
	Error    error
	Started  time.Time
	Finished time.Time
}

// Inconclusive: the default interface was gone or replaced while the test ran, so its error says nothing of the server.
func (r *TCPingResult) Inconclusive(outage *Outage) bool {
	return r.Error != nil && !errors.Is(r.Error, ErrTestAborted) && !errors.Is(r.Error, context.Canceled) &&
		outage.Overlaps(r.Started, r.Finished)
}

// DomainResolver resolves a deduplicated list of hostnames into IP addresses.
// Per-domain failures are returned in domainErrors; a non-nil error fails every domain lookup.
type DomainResolver func(ctx context.Context, domains []string) (addrs map[string][]netip.Addr, domainErrors map[string]error, err error)

func BatchTCPing(ctx context.Context, targets []TCPingTarget, resolver DomainResolver, controlFunc control.Func, maxConcurrency int, timeout time.Duration) []*TCPingResult {
	results := BatchTCPingTo(ctx, targets, resolver, controlFunc, maxConcurrency, timeout, TCPingReporter.AddResult)
	TCPingReporter.Reclaim(results)
	return results
}

// BatchTCPingTo probes targets concurrently via direct TCP handshakes and hands every finished result to publish;
// aborted targets are returned in input order with ErrTestAborted and never published.
func BatchTCPingTo(ctx context.Context, targets []TCPingTarget, resolver DomainResolver, controlFunc control.Func, maxConcurrency int, timeout time.Duration, publish func(*TCPingResult)) []*TCPingResult {
	if len(targets) == 0 {
		return nil
	}
	if timeout <= 0 {
		timeout = TCPingTimeout
	}
	maxConcurrency = normalizeConcurrency(maxConcurrency)

	type parsedTarget struct {
		target TCPingTarget
		ip     netip.Addr
		host   string
		err    error
	}

	parsed := make([]parsedTarget, len(targets))
	seenDomains := make(map[string]struct{})
	var uniqueDomains []string

	for i, target := range targets {
		p := parsedTarget{target: target}
		if target.Port <= 0 || target.Port > 65535 {
			p.err = fmt.Errorf("invalid port %d", target.Port)
		} else {
			ip, host, err := parseTCPingHost(target.Address)
			if err != nil {
				p.err = err
			} else if ip.IsValid() {
				p.ip = ip
			} else {
				p.host = host
				if _, seen := seenDomains[host]; !seen {
					seenDomains[host] = struct{}{}
					uniqueDomains = append(uniqueDomains, host)
				}
			}
		}
		parsed[i] = p
	}

	var (
		resolvedAddrs map[string][]netip.Addr
		domainErrors  map[string]error
		resolveErr    error
	)
	if len(uniqueDomains) > 0 {
		if ctx.Err() != nil {
			resolveErr = ErrTestAborted
		} else if resolver == nil {
			resolveErr = errors.New("no domain resolver configured")
		} else {
			resolvedAddrs, domainErrors, resolveErr = resolver(ctx, uniqueDomains)
			if ctx.Err() != nil {
				resolveErr = ErrTestAborted
			}
		}
	}

	results := make([]*TCPingResult, len(targets))
	semaphore := make(chan struct{}, maxConcurrency)
	var wg sync.WaitGroup

	for i, item := range parsed {
		wg.Add(1)
		go func(idx int, pt parsedTarget) {
			defer wg.Done()

			select {
			case semaphore <- struct{}{}:
				defer func() { <-semaphore }()
			case <-ctx.Done():
				now := time.Now()
				results[idx] = &TCPingResult{Tag: pt.target.Tag, Error: ErrTestAborted, Started: now, Finished: now}
				return
			}

			if ctx.Err() != nil {
				now := time.Now()
				results[idx] = &TCPingResult{Tag: pt.target.Tag, Error: ErrTestAborted, Started: now, Finished: now}
				return
			}

			res := probeTCPingTarget(ctx, pt.target, pt.ip, pt.host, pt.err, resolvedAddrs, domainErrors, resolveErr, controlFunc, timeout)
			results[idx] = res
			if publish != nil && !errors.Is(res.Error, ErrTestAborted) && !errors.Is(res.Error, context.Canceled) {
				publish(res)
			}
		}(i, item)
	}

	wg.Wait()
	return results
}

func probeTCPingTarget(
	ctx context.Context,
	target TCPingTarget,
	literalIP netip.Addr,
	host string,
	parseErr error,
	resolvedAddrs map[string][]netip.Addr,
	domainErrors map[string]error,
	resolveErr error,
	controlFunc control.Func,
	timeout time.Duration,
) (res *TCPingResult) {
	started := time.Now()
	defer func() {
		if recovered := recover(); recovered != nil {
			log.Printf("panic in tcping: %v\n%s", recovered, debug.Stack())
			res = &TCPingResult{Tag: target.Tag, Error: fmt.Errorf("test panicked: %v", recovered), Started: started, Finished: time.Now()}
		}
	}()

	if parseErr != nil {
		return &TCPingResult{Tag: target.Tag, Error: parseErr, Started: started, Finished: time.Now()}
	}

	var candidates []netip.Addr
	if literalIP.IsValid() {
		candidates = []netip.Addr{literalIP}
	} else {
		if resolveErr != nil {
			return &TCPingResult{Tag: target.Tag, Error: resolveErr, Started: started, Finished: time.Now()}
		}
		if err := domainErrors[host]; err != nil {
			return &TCPingResult{Tag: target.Tag, Error: err, Started: started, Finished: time.Now()}
		}
		candidates = orderTCPingCandidates(resolvedAddrs[host])
		if len(candidates) == 0 {
			return &TCPingResult{Tag: target.Tag, Error: fmt.Errorf("no addresses resolved for %s", host), Started: started, Finished: time.Now()}
		}
	}

	duration, err := dialTCPingCandidates(ctx, candidates, uint16(target.Port), controlFunc, timeout)
	if err != nil {
		if ctx.Err() != nil {
			err = ErrTestAborted
		}
		return &TCPingResult{Tag: target.Tag, Error: err, Started: started, Finished: time.Now()}
	}
	if duration < time.Millisecond {
		duration = time.Millisecond
	}
	return &TCPingResult{Tag: target.Tag, Duration: duration, Started: started, Finished: time.Now()}
}

func parseTCPingHost(raw string) (netip.Addr, string, error) {
	host := strings.TrimSpace(raw)
	if strings.HasPrefix(host, "[") && strings.HasSuffix(host, "]") {
		host = strings.TrimSpace(host[1 : len(host)-1])
	}
	if host == "" {
		return netip.Addr{}, "", errors.New("empty server address")
	}
	if ip, err := netip.ParseAddr(host); err == nil {
		return ip.Unmap(), "", nil
	}
	return netip.Addr{}, strings.ToLower(host), nil
}

// Interleaves IPv4 and IPv6 addresses (deduplicated, capped) so a broken address family does not starve the other.
func orderTCPingCandidates(raw []netip.Addr) []netip.Addr {
	var v4, v6 []netip.Addr
	seen := make(map[netip.Addr]struct{}, len(raw))
	for _, addr := range raw {
		if !addr.IsValid() {
			continue
		}
		addr = addr.Unmap()
		if _, ok := seen[addr]; ok {
			continue
		}
		seen[addr] = struct{}{}
		if addr.Is4() {
			v4 = append(v4, addr)
		} else {
			v6 = append(v6, addr)
		}
	}
	out := make([]netip.Addr, 0, min(len(v4)+len(v6), tcpingMaxResolvedIPs))
	for i := 0; len(out) < tcpingMaxResolvedIPs && (i < len(v4) || i < len(v6)); i++ {
		if i < len(v4) {
			out = append(out, v4[i])
		}
		if len(out) < tcpingMaxResolvedIPs && i < len(v6) {
			out = append(out, v6[i])
		}
	}
	return out
}

func dialTCPingCandidates(ctx context.Context, candidates []netip.Addr, port uint16, controlFunc control.Func, timeout time.Duration) (time.Duration, error) {
	dialCtx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()

	if len(candidates) == 1 {
		return dialSingleTCPing(dialCtx, candidates[0], port, controlFunc)
	}

	type attempt struct {
		duration time.Duration
		err      error
	}

	results := make(chan attempt, len(candidates))
	var wg sync.WaitGroup
	launch := func(addr netip.Addr) {
		wg.Add(1)
		go func() {
			defer wg.Done()
			dur, err := dialSingleTCPing(dialCtx, addr, port, controlFunc)
			results <- attempt{duration: dur, err: err}
		}()
	}

	started := 0
	completed := 0
	var firstErr error

	launch(candidates[started])
	started++

	timer := time.NewTimer(tcpingFallbackDelay)
	defer timer.Stop()

	for completed < len(candidates) {
		var tick <-chan time.Time
		if started < len(candidates) {
			tick = timer.C
		}
		select {
		case res := <-results:
			completed++
			if res.err == nil {
				cancel()
				wg.Wait()
				return res.duration, nil
			}
			if firstErr == nil {
				firstErr = res.err
			}
			if started < len(candidates) {
				launch(candidates[started])
				started++
				if started < len(candidates) {
					if !timer.Stop() {
						select {
						case <-timer.C:
						default:
						}
					}
					timer.Reset(tcpingFallbackDelay)
				}
			}
		case <-tick:
			launch(candidates[started])
			started++
			if started < len(candidates) {
				timer.Reset(tcpingFallbackDelay)
			}
		case <-dialCtx.Done():
			cancel()
			wg.Wait()
			if firstErr != nil && ctx.Err() == nil {
				return 0, firstErr
			}
			return 0, dialCtx.Err()
		}
	}

	wg.Wait()
	if firstErr == nil {
		firstErr = errors.New("tcp dial failed")
	}
	return 0, firstErr
}

func dialSingleTCPing(ctx context.Context, addr netip.Addr, port uint16, controlFunc control.Func) (time.Duration, error) {
	dialer := net.Dialer{Control: controlFunc}
	begin := time.Now()
	conn, err := dialer.DialContext(ctx, "tcp", netip.AddrPortFrom(addr, port).String())
	if err != nil {
		return 0, err
	}
	dur := time.Since(begin)
	_ = conn.Close()
	return dur, nil
}
