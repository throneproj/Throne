package mobile

import (
	"context"
	"time"

	"ThroneCore/internal/probe"
	"ThroneCore/internal/testenv"

	box "github.com/sagernet/sing-box"
	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/option"
	E "github.com/sagernet/sing/common/exceptions"
)

const testReportInterval = 200 * time.Millisecond

var errInstanceNotRunning = E.New("instance is not running")

// One request shape for every probe kind: the speed-test fields are ignored by the URL and IP tests.
// The tag and full-config lists stay unexported because gomobile binds no slice but []byte.
type TestRequest struct {
	CoreConfig              string
	XrayConfig              string
	NeedXray                bool
	XrayOutboundDNSStrategy string
	URL                     string
	MaxConcurrency          int32
	TimeoutMs               int32
	UseDefaultOutbound      bool
	TestCurrent             bool

	// URL test: whether a server that passes also carries data (the desktop's TestReq.check_stall).
	CheckStall bool

	TestDownload       bool
	TestUpload         bool
	SimpleDownload     bool
	SimpleDownloadAddr string

	// IP test: an exit_lookup_provider id; "" or "auto" tries several.
	IPProvider string

	// Service test: the definitions document, "" = the embedded default.
	ServiceChecks string
	SkipIPInfo    bool

	// ScanURLTest: when the URL's answer has no CF-RAY, ask Cloudflare's trace for the colo.
	TraceColo bool

	tags            []string
	xrayFullConfigs []string
	vpnEndpointTags []string
	serviceOnly     []string
}

func (r *TestRequest) AddOutboundTag(tag string) {
	r.tags = append(r.tags, tag)
}

// URL tests only: an OpenVPN/OpenConnect endpoint tag whose tunnel state is reported when its test fails.
func (r *TestRequest) AddVPNEndpointTag(tag string) {
	r.vpnEndpointTags = append(r.vpnEndpointTags, tag)
}

func (r *TestRequest) AddXrayFullConfig(config string) {
	r.xrayFullConfigs = append(r.xrayFullConfigs, config)
}

type URLTestHandler interface {
	// inconclusive: the default interface was gone or replaced while this test ran, so err says nothing about the server
	// (the desktop's URLTestResp.inconclusive). Never set for a pass or an aborted test.
	OnResult(tag string, latencyMs int32, err string, inconclusive bool)
	// After the results, for a tag that passed but freezes under load (URLTestResp.stalled). Only with CheckStall.
	OnStalled(tag string)
	// After the results, once per AddVPNEndpointTag tag whose test failed: whether that tunnel is up anyway (the
	// desktop's TestResp.vpn_status).
	OnVPNStatus(tag string, connected bool, state string, err string)
	OnDone()
}

type IPTestHandler interface {
	OnResult(tag string, ip string, countryCode string, err string)
	OnDone()
}

type SpeedTestResult struct {
	Tag           string
	DlSpeed       string
	UlSpeed       string
	Latency       int32
	ServerName    string
	ServerCountry string
	Error         string
	Cancelled     bool
	DlBytes       int64
	UlBytes       int64
	Running       bool
}

type SpeedTestHandler interface {
	OnResult(result *SpeedTestResult)
	OnDone()
}

// The probe box gets no PlatformLogWriter: it shares no cache.db and keeps no accounting.
func prepareTestEnv(current *Instance, testCurrent bool, platform PlatformInterface, request *TestRequest) (*testenv.Env[*boxHandle], error) {
	if testCurrent {
		if current == nil || !current.running() {
			return nil, errInstanceNotRunning
		}
		return testenv.Current(current.handle, request.tags, request.UseDefaultOutbound), nil
	}

	installProtector(platform)

	envRequest := testenv.Request{
		NeedXray:           request.NeedXray,
		XrayConfig:         request.XrayConfig,
		XrayFullConfigs:    request.xrayFullConfigs,
		XrayDNSStrategy:    request.XrayOutboundDNSStrategy,
		Tags:               request.tags,
		UseDefaultOutbound: request.UseDefaultOutbound,
		BoxRunning:         runningInstances.Load() > 0,
	}
	// No egress, as for the running instance: the protect controller covers the probe's Xray sockets.
	return testenv.Prepare(envRequest, nil, func(publish func(context.Context), isolate func(*option.Options)) (*boxHandle, func(), error) {
		var platformInterface adapter.PlatformInterface
		if platform != nil {
			platformInterface = newPlatformInterfaceWrapper(platform)
		}
		ctx := newBoxContext(platform, platformInterface)
		options, err := parseConfig(ctx, request.CoreConfig)
		if err != nil {
			return nil, nil, err
		}
		isolate(&options)
		probe.LimitWireGuardWorkers(&options)
		probe.CollectXrayProbeRoutes(&options, request.XrayConfig, request.xrayFullConfigs).Register(ctx)
		ctx, cancel := context.WithCancel(ctx)
		boxInstance, err := box.New(box.Options{
			Context: ctx,
			Options: options,
		})
		if err != nil {
			cancel()
			return nil, nil, E.Cause(err, "create service")
		}
		// Before Start, which flushes the lines logged so far; a disabled log is a no-op factory.
		logFactory := boxInstance.LogFactory()
		logFactory.AttachPlatformWriter(testLogWriter{level: logFactory.Level()})
		publish(ctx)
		closeBox := func() { closeBoxWithTimeout(cancel, boxInstance, boxCloseTimeout, false) }
		if err = boxInstance.Start(); err != nil {
			closeBox()
			return nil, nil, E.Cause(err, "start service")
		}
		return &boxHandle{ctx: ctx, Box: boxInstance}, closeBox, nil
	})
}

func errorString(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}

// Results reach the handler as they land, the way the desktop polls QueryURLTest / QueryIPTest, by draining the
// probe's result buffer while the batch runs; the batch's return value then fills in whatever the drain missed
// (aborted tags are never published to the buffer).
type testReporter[T any] struct {
	source   func(accept func(*T) bool) []*T
	tagOf    func(*T) string
	emit     func(*T)
	tags     map[string]struct{}
	reported map[string]struct{}
}

func newTestReporter[T any](tags []string, source func(accept func(*T) bool) []*T, tagOf func(*T) string, emit func(*T)) *testReporter[T] {
	reporter := &testReporter[T]{
		source:   source,
		tagOf:    tagOf,
		emit:     emit,
		tags:     make(map[string]struct{}, len(tags)),
		reported: make(map[string]struct{}, len(tags)),
	}
	for _, tag := range tags {
		reporter.tags[tag] = struct{}{}
	}
	return reporter
}

func (r *testReporter[T]) ours(result *T) bool {
	_, ours := r.tags[r.tagOf(result)]
	return ours
}

func (r *testReporter[T]) report(result *T) {
	if result == nil {
		return
	}
	tag := r.tagOf(result)
	if _, done := r.reported[tag]; done {
		return
	}
	r.reported[tag] = struct{}{}
	r.emit(result)
}

func (r *testReporter[T]) drain() {
	for _, result := range r.source(r.ours) {
		r.report(result)
	}
}

func (r *testReporter[T]) run(batch func() []*T) {
	stop := make(chan struct{})
	stopped := make(chan struct{})
	go func() {
		defer close(stopped)
		ticker := time.NewTicker(testReportInterval)
		defer ticker.Stop()
		for {
			select {
			case <-stop:
				return
			case <-ticker.C:
				r.drain()
			}
		}
	}()
	results := batch()
	close(stop)
	<-stopped
	r.drain()
	for _, result := range results {
		r.report(result)
	}
}

// current is only consulted when request.TestCurrent is set; platform wires protect, the interface
// monitor and the local DNS transport into the probe box and may be nil off-device.
func StartURLTest(current *Instance, platform PlatformInterface, request *TestRequest, handler URLTestHandler) error {
	if request == nil || handler == nil {
		return E.New("nil request or handler")
	}
	// Taken before the box is built and held: StopTests rearms a fresh context, uncancelled.
	testCtx := probe.TestContext()
	if request.TestCurrent {
		testCtx = probe.LiveInstance(testCtx)
	}
	env, err := prepareTestEnv(current, request.TestCurrent, platform, request)
	if err != nil {
		return err
	}
	// The live instance too: without mux, a lone request also pays for the proxy's handshakes.
	const twice = true
	timeout := time.Duration(request.TimeoutMs) * time.Millisecond
	// A probe box's monitor follows the same default network as the running box's, and is the only one when none runs.
	outage, stopWatch := probe.WatchOutage(env.Box.Network().InterfaceMonitor())
	go func() {
		defer handler.OnDone()
		defer env.Close()
		defer stopWatch()
		var results []*probe.URLTestResult
		newTestReporter(env.Tags, probe.URLReporter.Take,
			func(result *probe.URLTestResult) string { return result.Tag },
			func(result *probe.URLTestResult) {
				handler.OnResult(result.Tag, int32(result.Duration.Milliseconds()), errorString(result.Error),
					result.Inconclusive(outage))
			},
		).run(func() []*probe.URLTestResult {
			results = probe.BatchURLTest(testCtx, env.Box, env.Tags, request.URL, int(request.MaxConcurrency), twice, timeout,
				request.CheckStall)
			return results
		})
		for _, result := range results {
			if result.Froze(outage) {
				handler.OnStalled(result.Tag)
			}
		}
		for _, status := range probe.FailedVPNs(env.Box, request.vpnEndpointTags, results) {
			handler.OnVPNStatus(status.Tag, status.Connected, status.State, status.Error)
		}
	}()
	return nil
}

// Always builds its own box: there is no test-current variant of an IP test.
func StartIPTest(platform PlatformInterface, request *TestRequest, handler IPTestHandler) error {
	if request == nil || handler == nil {
		return E.New("nil request or handler")
	}
	testCtx := probe.TestContext()
	env, err := prepareTestEnv(nil, false, platform, request)
	if err != nil {
		return err
	}
	timeout := time.Duration(request.TimeoutMs) * time.Millisecond
	go func() {
		defer handler.OnDone()
		defer env.Close()
		newTestReporter(env.Tags, probe.IPReporter.Take,
			func(result *probe.IPTestResult) string { return result.Tag },
			func(result *probe.IPTestResult) {
				handler.OnResult(result.Tag, result.Result.IP, result.Result.CountryCode, errorString(result.Error))
			},
		).run(func() []*probe.IPTestResult {
			return probe.BatchIPTest(testCtx, env.Box, env.Tags, int(request.MaxConcurrency), true, timeout, request.IPProvider)
		})
	}()
	return nil
}

func flattenSpeedTestResult(result probe.SpeedTestResult, running bool) *SpeedTestResult {
	return &SpeedTestResult{
		Tag:           result.Tag,
		DlSpeed:       result.DlSpeed,
		UlSpeed:       result.UlSpeed,
		Latency:       result.Latency,
		ServerName:    result.ServerName,
		ServerCountry: result.ServerCountry,
		Error:         errorString(result.Error),
		Cancelled:     result.Cancelled,
		DlBytes:       result.DlBytes,
		UlBytes:       result.UlBytes,
		Running:       running,
	}
}

func StartSpeedTest(current *Instance, platform PlatformInterface, request *TestRequest, handler SpeedTestHandler) error {
	if request == nil || handler == nil {
		return E.New("nil request or handler")
	}
	options := probe.SpeedTestOptions{
		Download:      request.TestDownload,
		Upload:        request.TestUpload,
		Simple:        request.SimpleDownload,
		SimpleAddress: request.SimpleDownloadAddr,
		Timeout:       time.Duration(request.TimeoutMs) * time.Millisecond,
	}
	if !options.Download && !options.Upload && !options.Simple {
		return E.New("cannot run empty test")
	}
	testCtx := probe.TestContext()
	if request.TestCurrent {
		testCtx = probe.LiveInstance(testCtx)
	}
	env, err := prepareTestEnv(current, request.TestCurrent, platform, request)
	if err != nil {
		return err
	}
	cold := !request.TestCurrent
	go func() {
		defer handler.OnDone()
		defer env.Close()
		for _, result := range probe.BatchSpeedTest(testCtx, env.Box, env.Tags, cold, options) {
			handler.OnResult(flattenSpeedTestResult(*result, false))
		}
	}()
	return nil
}

// Live progress of the speed test in flight; Running is false once it has finished.
func QuerySpeedTest() *SpeedTestResult {
	result, running := probe.SpTQuerier.Result()
	return flattenSpeedTestResult(result, running)
}

func StopTests() {
	probe.CancelTests()
}
