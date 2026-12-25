package probe

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"sync"
	"sync/atomic"
	"time"
)

var SpTQuerier SpeedTestResultQuerier

const (
	speedtestSampleInterval = 50 * time.Millisecond
	speedtestTimeout        = 5 * time.Second
)

type SpeedTestResult struct {
	Tag           string
	DlSpeed       string
	UlSpeed       string
	Latency       int32
	ServerName    string
	ServerCountry string
	Error         error
	Cancelled     bool
	DlBytes       int64 // credited to per-config traffic stats
	UlBytes       int64
}

type SpeedTestResultQuerier struct {
	isRunning bool
	current   SpeedTestResult
	mu        sync.RWMutex
}

func (s *SpeedTestResultQuerier) Result() (SpeedTestResult, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.current, s.isRunning
}

func (s *SpeedTestResultQuerier) storeResult(result *SpeedTestResult) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.current = *result
}

func (s *SpeedTestResultQuerier) setIsRunning(isRunning bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.isRunning = isRunning
}

// The sampling loop reads the total mid-copy, which a bytes.Buffer cannot serve safely.
type countingWriter struct{ n atomic.Int64 }

func (w *countingWriter) Write(p []byte) (int, error) {
	w.n.Add(int64(len(p)))
	return len(p), nil
}

type SpeedTestOptions struct {
	Download, Upload bool
	// Times one plain download of SimpleAddress instead.
	Simple        bool
	SimpleAddress string
	Timeout       time.Duration
}

// One tag at a time, as parallel tests would share the bandwidth. Nothing is published before the batch returns.
func BatchSpeedTest(ctx context.Context, i Box, outboundTags []string, cold bool, options SpeedTestOptions) []*SpeedTestResult {
	return runBatch(ctx, i, outboundTags, 1, batchProbe[SpeedTestResult]{
		timeout: FetchServersTimeout,
		cold:    cold,
		run: func(ctx context.Context, tag string, via *route) *SpeedTestResult {
			res := &SpeedTestResult{Tag: tag}
			test := serverSpeedTest
			if options.Simple {
				test = simpleDownloadTest
			}
			if err := test(ctx, via, res, options); err != nil && !errors.Is(err, context.Canceled) {
				res.Error = err
				fmt.Println("Failed to speedtest with err:", err)
			}
			if !options.Download && !options.Simple {
				res.DlSpeed = ""
			}
			if !options.Upload {
				res.UlSpeed = ""
			}
			return res
		},
		fail: func(tag string, err error, _ time.Time) *SpeedTestResult {
			return &SpeedTestResult{Tag: tag, Error: err}
		},
		failure: func(r *SpeedTestResult) *error { return &r.Error },
		publish: func(*SpeedTestResult) {},
	})
}

// Shows the numbers of a running test until it is over or stopped.
func sampleUntil(ctx context.Context, done <-chan struct{}, res *SpeedTestResult, sample func()) error {
	SpTQuerier.setIsRunning(true)
	defer SpTQuerier.setIsRunning(false)
	ticker := time.NewTicker(speedtestSampleInterval)
	defer ticker.Stop()
	for over := false; !over; {
		select {
		case <-ticker.C:
			sample()
			SpTQuerier.storeResult(res)
		case <-done:
			over = true
		case <-ctx.Done():
			over = true
		}
	}
	// A stop also ends the test itself, so done can win over ctx.
	err := ctx.Err()
	res.Cancelled = err != nil
	return err
}

func simpleDownloadTest(ctx context.Context, via *route, res *SpeedTestResult, options SpeedTestOptions) error {
	timeout := options.Timeout
	if timeout <= 0 {
		timeout = URLTestTimeout
	}
	client, closeClient := via.httpClient()
	defer closeClient()
	client.Timeout = timeout + via.first - via.regular

	res.ServerName = "N/A"
	res.ServerCountry = "N/A"

	reqCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, "GET", options.SimpleAddress, nil)
	if err != nil {
		return err
	}

	done := make(chan struct{})
	// Written by the download goroutine while the sampling loop reads them.
	var counted countingWriter
	var startNs atomic.Int64
	var latencyMs atomic.Int32
	// Only read after <-done, which orders it against the goroutine's write.
	var downloadErr error

	go func() {
		defer close(done)
		reqStart := time.Now()
		resp, err := client.Do(req)
		if err != nil {
			downloadErr = err
			return
		}
		defer resp.Body.Close()
		latencyMs.Store(int32(time.Since(reqStart).Milliseconds()))
		startNs.Store(time.Now().UnixNano())
		// The time a tunnel may take to start does not make the download longer.
		limit := time.AfterFunc(timeout, cancel)
		defer limit.Stop()
		_, _ = io.Copy(&counted, resp.Body)
	}()

	sample := func() {
		n := counted.n.Load()
		if start := startNs.Load(); start != 0 {
			res.DlSpeed = BrateToStr(CalculateBRate(float64(n), time.Unix(0, start)))
		}
		res.DlBytes = n
		res.Latency = latencyMs.Load()
	}
	if err := sampleUntil(ctx, done, res, sample); err != nil {
		return err
	}
	res.Error = downloadErr
	sample()
	SpTQuerier.storeResult(res)
	return downloadErr
}

func serverSpeedTest(ctx context.Context, via *route, res *SpeedTestResult, options SpeedTestOptions) error {
	timeout := options.Timeout
	if timeout <= 0 {
		timeout = speedtestTimeout
	}
	srv, closeClient, err := getSpeedtestServer(ctx, via)
	if err != nil {
		return err
	}
	defer closeClient()
	res.ServerName = srv.Name
	res.ServerCountry = srv.Country

	done := make(chan struct{})
	// Only read after <-done, which orders it against the goroutine's write.
	var testErr error

	go func() {
		defer func() { close(done) }()
		if options.Download {
			timeoutCtx, cancel := context.WithTimeout(ctx, timeout)
			defer cancel()
			if e := srv.DownloadTestContext(timeoutCtx); e != nil && !errors.Is(e, context.Canceled) {
				testErr = e
				return
			}
		}
		if options.Upload {
			timeoutCtx, cancel := context.WithTimeout(ctx, timeout)
			defer cancel()
			if e := srv.UploadTestContext(timeoutCtx); e != nil && !errors.Is(e, context.Canceled) {
				testErr = e
				return
			}
		}
	}()

	sample := func(dlSpeed, ulSpeed float64) {
		res.DlSpeed = BrateToStr(dlSpeed)
		res.UlSpeed = BrateToStr(ulSpeed)
		res.DlBytes = srv.Context.GetTotalDownload()
		res.UlBytes = srv.Context.GetTotalUpload()
		res.Latency = int32(srv.Latency.Milliseconds())
	}
	err = sampleUntil(ctx, done, res, func() {
		sample(srv.Context.GetEWMADownloadRate(), srv.Context.GetEWMAUploadRate())
	})
	if err != nil {
		return err
	}
	res.Error = testErr
	sample(float64(srv.DLSpeed), float64(srv.ULSpeed))
	SpTQuerier.storeResult(res)
	return testErr
}
