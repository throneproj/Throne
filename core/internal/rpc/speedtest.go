package rpc

import (
	"context"
	"errors"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/probe"
)

func speedTestResultToProto(res probe.SpeedTestResult) *gen.SpeedTestResult {
	return &gen.SpeedTestResult{
		DlSpeed:       To(res.DlSpeed),
		UlSpeed:       To(res.UlSpeed),
		Latency:       To(res.Latency),
		OutboundTag:   To(res.Tag),
		Error:         To(errorText(res.Error)),
		ServerName:    To(res.ServerName),
		ServerCountry: To(res.ServerCountry),
		Cancelled:     To(res.Cancelled),
		DlBytes:       To(res.DlBytes),
		UlBytes:       To(res.UlBytes),
	}
}

func speedTestOptions(in *gen.SpeedTestRequest) probe.SpeedTestOptions {
	return probe.SpeedTestOptions{
		Download:      in.GetTestDownload(),
		Upload:        in.GetTestUpload(),
		Simple:        in.GetSimpleDownload(),
		SimpleAddress: in.GetSimpleDownloadAddr(),
		Timeout:       time.Duration(in.GetTimeoutMs()) * time.Millisecond,
	}
}

func (s *server) SpeedTest(ctx context.Context, in *gen.SpeedTestRequest) (*gen.SpeedTestResponse, error) {
	options := speedTestOptions(in)
	if !options.Download && !options.Upload && !options.Simple {
		return nil, errors.New("cannot run empty test")
	}

	current := in.GetTestCurrent()
	testCtx := probe.TestContext()
	if current {
		testCtx = probe.LiveInstance(testCtx)
	}
	env, err := prepareTestEnv(current, in.GetNeedXray(), in.GetXrayConfig(),
		in.XrayFullConfigs, in.GetConfig(), in.OutboundTags, in.GetUseDefaultOutbound(),
		in.GetXrayOutboundDnsStrategy())
	if err != nil {
		if errors.Is(err, errInstanceNotRunning) {
			return &gen.SpeedTestResponse{Results: []*gen.SpeedTestResult{{
				OutboundTag: To("proxy"),
				Error:       To(err.Error()),
			}}}, nil
		}
		return nil, err
	}
	defer env.Close()

	results := probe.BatchSpeedTest(testCtx, env.Box, env.Tags, !current, options)

	res := make([]*gen.SpeedTestResult, 0, len(results))
	for _, data := range results {
		res = append(res, speedTestResultToProto(*data))
	}

	return &gen.SpeedTestResponse{Results: res}, nil
}

func (s *server) QuerySpeedTest(context.Context, *gen.EmptyReq) (*gen.QuerySpeedTestResponse, error) {
	res, isRunning := probe.SpTQuerier.Result()
	return &gen.QuerySpeedTestResponse{
		Result:    speedTestResultToProto(res),
		IsRunning: To(isRunning),
	}, nil
}
