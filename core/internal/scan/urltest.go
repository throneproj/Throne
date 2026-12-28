package scan

import (
	"time"

	"ThroneCore/internal/probe"
	"ThroneCore/internal/testenv"
	"ThroneCore/internal/vpnauth"

	tun "github.com/sagernet/sing-tun"
)

type URLTestRequest struct {
	SessionID string
	// The targets in the session's events, aligned with the outbound tags.
	Labels      []string
	URL         string
	Concurrency int
	WarmLatency bool
	Timeout     time.Duration
	TraceColo   bool
	// Their tunnel state is reported when their test fails.
	VPNTags []string
}

// URLTest tests the outbounds of the box build makes: Stop aborts it, StopTest never does, and results reach only the
// session.
func URLTest[B probe.Box](request URLTestRequest, monitor tun.DefaultInterfaceMonitor,
	build func() (*testenv.Env[B], error)) ([]*probe.URLTestResult, []*vpnauth.Status, error) {
	session, release, err := Acquire(request.SessionID)
	if err != nil {
		return nil, nil, err
	}
	defer release()
	egressLost, stopWatch := WatchEgress(monitor)
	defer stopWatch()
	if egressLost() {
		return nil, nil, ErrEgressLost
	}
	env, err := build()
	if err != nil {
		return nil, nil, err
	}
	defer env.Close()

	ctx := session.Context()
	labelOf := make(map[string]string, len(env.Tags))
	for idx, tag := range env.Tags {
		labelOf[tag] = tag
		if idx < len(request.Labels) && request.Labels[idx] != "" {
			labelOf[tag] = request.Labels[idx]
		}
	}
	publish := func(result *probe.URLTestResult) {
		// A probe cut short by Stop or an egress outage is not a measurement.
		if result.Error != nil && (ctx.Err() != nil || egressLost()) {
			return
		}
		session.RecordURL(labelOf[result.Tag], result.Duration, result.Error)
	}
	results := probe.BatchURLTestTo(ctx, env.Box, env.Tags, request.URL, request.Concurrency, request.WarmLatency,
		request.Timeout, request.TraceColo, publish)
	aborted := ctx.Err() != nil
	if !aborted && egressLost() {
		return nil, nil, ErrEgressLost
	}
	if aborted {
		// Teardown errors after Stop say nothing about the target; the app must not drop it as dead.
		for _, result := range results {
			if result.Error != nil {
				result.Error = probe.ErrTestAborted
			}
		}
	}
	return results, probe.FailedVPNs(env.Box, request.VPNTags, results), nil
}
