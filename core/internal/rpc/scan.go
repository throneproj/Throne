package rpc

import (
	"context"
	"errors"
	"net/netip"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/boxmain"
	"ThroneCore/internal/netmon"
	"ThroneCore/internal/scan"
	"ThroneCore/internal/testenv"
	"ThroneCore/internal/warpprobe"
)

func milliseconds(ms int32) time.Duration {
	return time.Duration(ms) * time.Millisecond
}

func scanProbeRequest(in *gen.ScanProbeRequest) scan.ProbeRequest {
	spec := in.GetSpec()
	entries := make([]scan.Entry, 0, len(spec.GetEntries()))
	for _, entry := range spec.GetEntries() {
		entries = append(entries, scan.Entry{CIDR: entry.GetCidr(), Port: entry.GetPort()})
	}
	dns, warp := in.GetDns(), in.GetWarp()
	return scan.ProbeRequest{
		Spec: scan.Spec{
			Entries:          entries,
			DefaultPorts:     spec.GetDefaultPorts(),
			PortMode:         spec.GetPortMode(),
			MaxHostsPerEntry: spec.GetMaxHostsPerEntry(),
			Shuffle:          spec.GetShuffle(),
			Seed:             scan.Seed(spec.GetSeed()),
		},
		Cursor:     in.GetCursor(),
		MaxTargets: int(in.GetMaxTargets()),
		DNS: scan.DNSOptions{
			Enabled:    dns.GetEnabled(),
			Protocol:   dns.GetProtocol(),
			ConfigJSON: dns.GetConfigJson(),
		},
		WARP: scan.WARPOptions{
			Enabled:    warp.GetEnabled(),
			ConfigJSON: warp.GetConfigJson(),
			Attempts:   int(warp.GetAttempts()),
			TimeoutMs:  warp.GetTimeoutMs(),
		},
		Concurrency:     int(in.GetConcurrency()),
		SpawnIntervalMs: in.GetSpawnIntervalMs(),
	}
}

func (s *server) ScanProbe(ctx context.Context, in *gen.ScanProbeRequest) (*gen.ScanProbeResponse, error) {
	request := scanProbeRequest(in)
	var session *scan.Session
	// Count-only touches no network: no session, so it still answers after StopScan.
	if request.MaxTargets > 0 {
		acquired, release, err := scan.Acquire(in.GetSessionId())
		if err != nil {
			return &gen.ScanProbeResponse{Error: To(err.Error())}, nil
		}
		defer release()
		session = acquired
		ctx = session.Context()
		if box := currentBox(); box != nil && request.WARP.Enabled {
			ctx = warpprobe.WithServices(ctx, box.Context())
		}
	}
	result, err := scan.Probe(ctx, session, scanEgress{}, request)
	out := &gen.ScanProbeResponse{
		Error:          To(errorText(err)),
		Total:          To(result.Total),
		NextCursor:     To(result.NextCursor),
		Aborted:        To(result.Aborted),
		SampledEntries: To(int32(result.SampledEntries)),
		InvalidEntries: To(int32(result.InvalidEntries)),
		Results:        make([]*gen.ScanProbeResult, 0, len(result.Results)),
	}
	for _, r := range result.Results {
		out.Results = append(out.Results, &gen.ScanProbeResult{
			Address:        To(r.Addr.String()),
			Port:           To(int32(r.Port)),
			Passed:         To(r.Passed),
			FailedPhase:    To(r.FailedPhase),
			Error:          To(r.Error),
			ProbePort:      To(int32(r.ProbePort)),
			LocalFailure:   To(r.LocalFailure),
			DnsMs:          To(r.DNSMs),
			DnsStage:       To(r.DNSStage),
			Sent:           To(r.Sent),
			Answered:       To(r.Answered),
			HandshakeMs:    To(r.HandshakeMs),
			ShortNamesOnly: To(r.ShortNamesOnly),
			DnsReason:      To(r.DNSReason),
		})
	}
	return out, nil
}

func (s *server) QueryScan(ctx context.Context, in *gen.QueryScanRequest) (*gen.QueryScanResponse, error) {
	out := &gen.QueryScanResponse{}
	session := scan.Lookup(in.GetSessionId())
	if session == nil {
		return out, nil
	}
	events, lastSeq := session.Events(in.GetAfterSeq())
	counters := session.Counters()
	out.LastSeq = To(lastSeq)
	out.Probed = To(counters.Probed)
	out.ProbePassed = To(counters.ProbePassed)
	out.UrlTested = To(counters.URLTested)
	out.UrlPassed = To(counters.URLPassed)
	out.Events = make([]*gen.ScanEvent, 0, len(events))
	for _, event := range events {
		out.Events = append(out.Events, &gen.ScanEvent{
			Seq:       To(event.Seq),
			Kind:      To(event.Kind),
			Phase:     To(event.Phase),
			Target:    To(event.Target),
			LatencyMs: To(event.LatencyMs),
			Error:     To(event.Error),
		})
	}
	return out, nil
}

func (s *server) StopScan(ctx context.Context, in *gen.StopScanRequest) (*gen.EmptyResp, error) {
	scan.Stop(in.GetSessionId())
	return &gen.EmptyResp{}, nil
}

func (s *server) ScanURLTest(ctx context.Context, in *gen.ScanURLTestRequest) (*gen.TestResp, error) {
	test := in.GetTest()
	if test == nil {
		return nil, errors.New("missing test request")
	}
	results, vpnStatus, err := scan.URLTest(scan.URLTestRequest{
		SessionID:   in.GetSessionId(),
		Labels:      in.GetTargetLabels(),
		URL:         test.GetUrl(),
		Concurrency: int(test.GetMaxConcurrency()),
		WarmLatency: in.GetWarmLatency(),
		Timeout:     milliseconds(test.GetTestTimeoutMs()),
		TraceColo:   in.GetTraceColo(),
		VPNTags:     test.VpnEndpointTags,
	}, netmon.Monitor(), func() (*testenv.Env[*boxmain.Box], error) {
		return prepareTestEnv(false, test.GetNeedXray(), test.GetXrayConfig(),
			test.XrayFullConfigs, test.GetConfig(), test.OutboundTags, test.GetUseDefaultOutbound(),
			test.GetXrayOutboundDnsStrategy())
	})
	if err != nil {
		return nil, err
	}
	out := &gen.TestResp{
		Results:   make([]*gen.URLTestResp, 0, len(results)),
		VpnStatus: vpnStatusesToProto(vpnStatus),
	}
	for _, result := range results {
		mapped := urlTestResultToProto(result)
		mapped.Colo = To(result.Colo)
		out.Results = append(out.Results, mapped)
	}
	return out, nil
}

func (s *server) ScanCheckNetwork(ctx context.Context, in *gen.ScanCheckNetworkRequest) (*gen.ScanCheckNetworkResponse, error) {
	out := &gen.ScanCheckNetworkResponse{}
	var (
		up  bool
		err error
	)
	if in.GetDns() {
		resolvers := systemResolvers()
		targets := make([]netip.AddrPort, 0, len(resolvers))
		for _, resolver := range resolvers {
			out.SystemResolvers = append(out.SystemResolvers, resolver.String())
			targets = append(targets, netip.AddrPortFrom(resolver, 53))
		}
		up, err = scan.CheckNetworkDNS(ctx, scanEgress{}, targets, milliseconds(in.GetTimeoutMs()))
	} else {
		up, err = scan.CheckNetwork(ctx, scanEgress{}, in.GetTargets(), milliseconds(in.GetTimeoutMs()))
	}
	out.Up = To(up)
	if err != nil {
		out.Error = To(err.Error())
	}
	return out, nil
}
