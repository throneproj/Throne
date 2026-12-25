package mobile

import (
	"context"
	"encoding/json"
	stdlog "log"
	"net/netip"
	"runtime/debug"
	"slices"
	"time"

	"ThroneCore/internal/scan"
	"ThroneCore/internal/testenv"
	"ThroneCore/internal/warpprobe"

	tun "github.com/sagernet/sing-tun"
	"github.com/sagernet/sing/common/control"
	E "github.com/sagernet/sing/common/exceptions"
)

// The libcore.proto scan messages as JSON keyed by their field names; an omitted field keeps the proto default, and a
// list is never null.
type scanProbeRequest struct {
	SessionID string `json:"session_id"`
	scan.ProbeRequest
}

type scanProbeResponse struct {
	Error string `json:"error"`
	scan.ProbeResponse
}

type queryScanResponse struct {
	Events  []scan.Event `json:"events"`
	LastSeq int64        `json:"last_seq"`
	scan.Counters
}

type scanCheckNetworkRequest struct {
	Targets   []string `json:"targets"`
	TimeoutMs int32    `json:"timeout_ms"`
	DNS       bool     `json:"dns"`
	// Android only: the physical network's DNS servers, IP literals; the desktop core finds its own.
	SystemResolvers []string `json:"system_resolvers"`
}

type scanCheckNetworkResponse struct {
	Up              bool     `json:"up"`
	Error           string   `json:"error"`
	SystemResolvers []string `json:"system_resolvers"`
}

// TestResp's results and vpn_status, the latter reduced to what StartURLTest reports.
type scanURLTestResult struct {
	OutboundTag string `json:"outbound_tag"`
	LatencyMs   int32  `json:"latency_ms"`
	Error       string `json:"error"`
	Colo        string `json:"colo"`
}

type scanVPNStatus struct {
	Tag       string `json:"tag"`
	Connected bool   `json:"connected"`
	State     string `json:"state"`
	Error     string `json:"error"`
}

type scanURLTestResponse struct {
	Results   []scanURLTestResult `json:"results"`
	VPNStatus []scanVPNStatus     `json:"vpn_status"`
}

func milliseconds(ms int32) time.Duration {
	return time.Duration(ms) * time.Millisecond
}

func notNull[T any](list []T) []T {
	if list == nil {
		return []T{}
	}
	return list
}

func scanJSON(value any) string {
	data, _ := json.Marshal(value)
	return string(data)
}

// A panic inside a gomobile call takes the whole process down; the desktop's dispatcher recovers every RPC.
func recoverScan(method string, fail func(error)) {
	if r := recover(); r != nil {
		stdlog.Printf("panic in %s: %v\n%s", method, r, debug.Stack())
		fail(E.New("core panic in ", method, ": ", r))
	}
}

func activeRunningInstance() *Instance {
	instance := activeInstance.Load()
	if instance == nil || !instance.running() {
		return nil
	}
	return instance
}

func runningInstanceMonitor() tun.DefaultInterfaceMonitor {
	if instance := activeRunningInstance(); instance != nil {
		return instance.interfaceMonitor
	}
	return nil
}

// The desktop's scanEgress: with no box running no Tun of ours is up and the OS routes; while one runs, protect takes
// scan sockets around its Tun, and a monitor without a default interface refuses rather than leak into it.
type scanEgress struct{}

func (scanEgress) Control() (control.Func, error) {
	instance := activeRunningInstance()
	if instance == nil {
		return nil, nil
	}
	if monitor := instance.interfaceMonitor; monitor != nil && monitor.DefaultInterface() == nil {
		return nil, scan.ErrNoEgress
	}
	// NewInstance installs the protector before Start; Close releases it only after the instance stops running.
	return protectDial, nil
}

// The caller's DNS servers as port-53 targets, filtered like the desktop's systemResolvers.
func systemResolverTargets(addresses []string) []netip.AddrPort {
	targets := make([]netip.AddrPort, 0, len(addresses))
	for _, address := range addresses {
		addr, err := netip.ParseAddr(address)
		if err != nil {
			continue
		}
		target := netip.AddrPortFrom(addr.Unmap(), 53)
		if !scan.UsableResolver(target.Addr()) || slices.Contains(targets, target) {
			continue
		}
		targets = append(targets, target)
	}
	return targets
}

func scanProbeJSON(result scan.ProbeResponse, err error) string {
	result.Results = notNull(result.Results)
	return scanJSON(scanProbeResponse{errorString(err), result})
}

// ScanProbe takes a ScanProbeRequest as JSON and answers a ScanProbeResponse as JSON; every failure, a malformed
// request included, comes back in its error. Blocks until the chunk is probed or StopScan aborts it.
func ScanProbe(requestJSON string) (out string) {
	failed := func(err error) string { return scanProbeJSON(scan.ProbeResponse{}, err) }
	defer recoverScan("ScanProbe", func(err error) { out = failed(err) })
	var in scanProbeRequest
	in.Spec.Shuffle = true
	if err := json.Unmarshal([]byte(requestJSON), &in); err != nil {
		return failed(E.Cause(err, "decode scan probe request"))
	}
	ctx := context.Background()
	var session *scan.Session
	// Count-only touches no network: no session, so it still answers after StopScan.
	if in.MaxTargets > 0 {
		acquired, release, err := scan.Acquire(in.SessionID)
		if err != nil {
			return failed(err)
		}
		defer release()
		session = acquired
		ctx = session.Context()
		if instance := activeRunningInstance(); instance != nil && in.WARP.Enabled {
			ctx = warpprobe.WithServices(ctx, instance.handle.Context())
		}
	}
	return scanProbeJSON(scan.Probe(ctx, session, scanEgress{}, in.ProbeRequest))
}

// QueryScan answers a QueryScanResponse as JSON: the session's events after afterSeq and its cumulative counters, all
// empty for a session never seen. A stopped session still reports its final events.
func QueryScan(sessionID string, afterSeq int64) string {
	var response queryScanResponse
	if session := scan.Lookup(sessionID); session != nil {
		response.Events, response.LastSeq = session.Events(afterSeq)
		response.Counters = session.Counters()
	}
	response.Events = notNull(response.Events)
	return scanJSON(response)
}

// StopScan aborts the session's probes and URL tests in flight, and every later one that names it is refused.
func StopScan(sessionID string) {
	scan.Stop(sessionID)
}

// ScanURLTest is the desktop's ScanURLTest over a probe box (TestCurrent is ignored): StopScan aborts it, StopTests
// never does, and results reach the session. labelsJSON is a JSON string array aligned with the outbound tags, their
// targets in the session's events. Returns {"results":[...],"vpn_status":[...]} like TestResp, vpn_status as
// {"tag","connected","state","error"} for failed AddVPNEndpointTag tags.
func ScanURLTest(platform PlatformInterface, sessionID string, request *TestRequest, labelsJSON string, warmLatency bool) (out string, err error) {
	defer recoverScan("ScanURLTest", func(panicErr error) { out, err = "", panicErr })
	if request == nil {
		return "", E.New("missing test request")
	}
	var labels []string
	if labelsJSON != "" {
		if err = json.Unmarshal([]byte(labelsJSON), &labels); err != nil {
			return "", E.Cause(err, "decode target labels")
		}
	}
	results, vpnStatus, err := scan.URLTest(scan.URLTestRequest{
		SessionID:   sessionID,
		Labels:      labels,
		URL:         request.URL,
		Concurrency: int(request.MaxConcurrency),
		WarmLatency: warmLatency,
		Timeout:     milliseconds(request.TimeoutMs),
		TraceColo:   request.TraceColo,
		VPNTags:     request.vpnEndpointTags,
	}, runningInstanceMonitor(), func() (*testenv.Env[*boxHandle], error) {
		return prepareTestEnv(nil, false, platform, request)
	})
	if err != nil {
		return "", err
	}
	response := scanURLTestResponse{
		Results:   make([]scanURLTestResult, 0, len(results)),
		VPNStatus: make([]scanVPNStatus, 0, len(vpnStatus)),
	}
	for _, result := range results {
		response.Results = append(response.Results, scanURLTestResult{
			OutboundTag: result.Tag,
			LatencyMs:   int32(result.Duration.Milliseconds()),
			Error:       errorString(result.Error),
			Colo:        result.Colo,
		})
	}
	for _, status := range vpnStatus {
		response.VPNStatus = append(response.VPNStatus, scanVPNStatus{
			Tag:       status.Tag,
			Connected: status.Connected,
			State:     status.State,
			Error:     status.Error,
		})
	}
	return scanJSON(response), nil
}

// ScanCheckNetwork takes a ScanCheckNetworkRequest as JSON and answers a ScanCheckNetworkResponse as JSON. With "dns"
// set it asks the request's "system_resolvers" (the physical network's DNS servers, IP literals) on port 53 instead of
// the targets, and the response lists the ones asked; up when none is usable.
func ScanCheckNetwork(requestJSON string) (out string) {
	failed := func(err error) string {
		return scanJSON(scanCheckNetworkResponse{Error: err.Error(), SystemResolvers: []string{}})
	}
	defer recoverScan("ScanCheckNetwork", func(err error) { out = failed(err) })
	var in scanCheckNetworkRequest
	if err := json.Unmarshal([]byte(requestJSON), &in); err != nil {
		return failed(E.Cause(err, "decode network check request"))
	}
	response := scanCheckNetworkResponse{SystemResolvers: []string{}}
	var (
		up  bool
		err error
	)
	if in.DNS {
		targets := systemResolverTargets(in.SystemResolvers)
		for _, target := range targets {
			response.SystemResolvers = append(response.SystemResolvers, target.Addr().String())
		}
		up, err = scan.CheckNetworkDNS(context.Background(), scanEgress{}, targets, milliseconds(in.TimeoutMs))
	} else {
		up, err = scan.CheckNetwork(context.Background(), scanEgress{}, in.Targets, milliseconds(in.TimeoutMs))
	}
	response.Up, response.Error = up, errorString(err)
	return scanJSON(response)
}
