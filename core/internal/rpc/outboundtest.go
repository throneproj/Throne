package rpc

import (
	"context"
	"errors"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/probe"

	"github.com/sagernet/sing-box/adapter"
	C "github.com/sagernet/sing-box/constant"
)

// Separate methods keep an older core from silently probing "proxy" with a private target.
type outboundTestRequest interface {
	GetTestCurrent() bool
	GetUseDefaultOutbound() bool
	GetOutboundTags() []string
}

func liveWireGuard(in outboundTestRequest) (probe.Box, adapter.Outbound, error) {
	tags := in.GetOutboundTags()
	if !in.GetTestCurrent() || in.GetUseDefaultOutbound() || len(tags) != 1 || tags[0] == "" {
		return nil, nil, errors.New("expected one explicit live outbound")
	}
	box := currentBox()
	if box == nil {
		return nil, nil, errInstanceNotRunning
	}
	outbound, err := selectedWireGuard(box.Outbound(), tags[0])
	return box, outbound, err
}

func selectedWireGuard(outbounds adapter.OutboundManager, tag string) (adapter.Outbound, error) {
	outbound, found := outbounds.Outbound(tag)
	if !found || outbound.Tag() != tag || outbound.Type() != C.TypeWireGuard {
		return nil, errors.New("requested WireGuard outbound is not running")
	}
	return outbound, nil
}

func (s *server) TestOutbound(_ context.Context, in *gen.TestReq) (*gen.TestResp, error) {
	ctx := probe.LiveInstance(probe.TestContext())
	box, outbound, err := liveWireGuard(in)
	if err != nil {
		return nil, err
	}
	if len(in.ProbeDnsServers) == 0 {
		return urlTestResponse(ctx, box, in.OutboundTags, in), nil
	}
	// A split tunnel might reach only its private resolvers. Never run the public URL or stall checks here.
	res := probe.TunnelDNSLatency(ctx, outbound, in.ProbeDnsServers, time.Duration(in.GetTestTimeoutMs())*time.Millisecond)
	return &gen.TestResp{Results: []*gen.URLTestResp{urlTestResultToProto(res)}}, nil
}

func (s *server) SpeedTestOutbound(_ context.Context, in *gen.SpeedTestRequest) (*gen.SpeedTestResponse, error) {
	ctx := probe.LiveInstance(probe.TestContext())
	box, outbound, err := liveWireGuard(in)
	if err != nil {
		return nil, err
	}
	options := speedTestOptions(in)
	var result *probe.SpeedTestResult
	switch {
	case options.Simple:
		result = probe.TunnelDownload(ctx, outbound, in.ProbeDnsServers, options)
	case len(in.ProbeDnsServers) != 0 || (!options.Download && !options.Upload):
		return nil, errors.New("expected a simple download for the selected tunnel")
	default:
		result = probe.BatchSpeedTest(ctx, box, in.OutboundTags, false, options)[0]
	}
	return &gen.SpeedTestResponse{Results: []*gen.SpeedTestResult{speedTestResultToProto(*result)}}, nil
}
