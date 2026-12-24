package probe

import (
	"cmp"
	"context"
	"io"
	"net/http"
	"strings"
	"time"

	"github.com/sagernet/sing-box/adapter"
)

var URLReporter resultBuffer[URLTestResult]

const (
	URLTestTimeout       = 5 * time.Second
	urlTestDrainLimit    = 64 * 1024
	cloudflareTraceURL   = "https://www.cloudflare.com/cdn-cgi/trace"
	cloudflareTraceLimit = 4 * 1024
)

type URLTestResult struct {
	Duration time.Duration
	Tag      string
	Error    error
	Started  time.Time
	Finished time.Time
	// The Cloudflare data center that served the request, e.g. "FRA"; "" when unknown.
	Colo string
	// Passed, but freezes under load. Set after publish, and only with checkStall.
	Stalled bool
	cold    time.Duration
}

func BatchURLTest(ctx context.Context, i Box, outboundTags []string, url string, maxConcurrency int, twice bool, timeout time.Duration, checkStall bool) []*URLTestResult {
	results := BatchURLTestTo(ctx, i, outboundTags, url, maxConcurrency, twice, timeout, false, URLReporter.AddResult)
	if checkStall {
		checkStalls(ctx, i, results)
	}
	URLReporter.Reclaim(results)
	return results
}

// BatchURLTestTo hands every finished result to publish; aborted tags are returned but never published. traceColo asks
// Cloudflare's trace for the colo when the test URL's own answer has no CF-RAY; that request never fails the test.
func BatchURLTestTo(ctx context.Context, i Box, outboundTags []string, url string, maxConcurrency int, twice bool, timeout time.Duration, traceColo bool, publish func(*URLTestResult)) []*URLTestResult {
	if timeout <= 0 {
		timeout = URLTestTimeout
	}

	return runBatch(ctx, i, outboundTags, maxConcurrency, batchProbe[URLTestResult]{
		run: func(ctx context.Context, tag string, outbound adapter.Outbound) *URLTestResult {
			started := time.Now()
			if err := awaitTunnels(ctx, i, tag); err != nil {
				return &URLTestResult{Tag: tag, Error: err, Started: started, Finished: time.Now()}
			}
			client, closeClient := outboundHTTPClient(ctx, i, tag, outbound)
			defer closeClient()
			client.CheckRedirect = func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }
			first, regular := requestTimeouts(i, tag, twice, timeout)
			duration, colo, err := urlTest(ctx, client, url, first)
			cold := duration
			if err == nil && twice {
				if again, againColo, againErr := urlTest(ctx, client, url, regular); againErr == nil {
					duration, colo = min(duration, again), cmp.Or(colo, againColo)
				}
			}
			if err == nil && colo == "" && traceColo {
				colo = traceCloudflareColo(ctx, client, regular)
			}
			return &URLTestResult{Duration: duration, Tag: tag, Error: err, Started: started, Finished: time.Now(), Colo: colo, cold: cold}
		},
		fail: func(tag string, err error) *URLTestResult {
			now := time.Now()
			return &URLTestResult{Tag: tag, Error: err, Started: now, Finished: now}
		},
		publish: publish,
	})
}

func urlTest(ctx context.Context, client *http.Client, url string, timeout time.Duration) (time.Duration, string, error) {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	begin := time.Now()
	req, err := http.NewRequestWithContext(ctx, "GET", url, nil)
	if err != nil {
		return 0, "", err
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, "", err
	}
	duration := time.Since(begin)
	// A body closed before EOF costs the connection, and the timed request would dial cold again.
	_, _ = io.CopyN(io.Discard, resp.Body, urlTestDrainLimit)
	_ = resp.Body.Close()
	return duration, rayColo(resp.Header.Get("CF-RAY")), nil
}

// "8a1b2c3d4e5f6789-FRA" -> "FRA".
func rayColo(ray string) string {
	dash := strings.LastIndexByte(ray, '-')
	if dash < 0 {
		return ""
	}
	return validColo(ray[dash+1:])
}

func traceCloudflareColo(ctx context.Context, client *http.Client, timeout time.Duration) string {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	req, err := http.NewRequestWithContext(ctx, "GET", cloudflareTraceURL, nil)
	if err != nil {
		return ""
	}
	resp, err := client.Do(req)
	if err != nil {
		return ""
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return ""
	}
	body, _ := io.ReadAll(io.LimitReader(resp.Body, cloudflareTraceLimit))
	for _, line := range strings.Split(string(body), "\n") {
		if value, found := strings.CutPrefix(strings.TrimSpace(line), "colo="); found {
			return validColo(value)
		}
	}
	return ""
}

func validColo(colo string) string {
	if len(colo) != 3 {
		return ""
	}
	for _, c := range colo {
		if c < 'A' || c > 'Z' {
			return ""
		}
	}
	return colo
}
