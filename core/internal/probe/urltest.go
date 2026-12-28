package probe

import (
	"cmp"
	"context"
	"errors"
	"io"
	"net/http"
	"slices"
	"strings"
	"time"

	"ThroneCore/internal/vpnauth"

	"github.com/sagernet/sing/common"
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

// Inconclusive: the default interface was gone or replaced while the test ran, so its error says nothing of the server.
func (r *URLTestResult) Inconclusive(outage *Outage) bool {
	return r.Error != nil && !errors.Is(r.Error, ErrTestAborted) && !errors.Is(r.Error, context.Canceled) &&
		outage.Overlaps(r.Started, r.Finished)
}

// Froze: Stalled, and not because the default interface was gone or replaced.
func (r *URLTestResult) Froze(outage *Outage) bool {
	return r.Stalled && !outage.Overlaps(r.Started, r.Finished)
}

// FailedVPNs reads the VPN endpoints among tags whose test failed. It never waits: the probe already sat out the
// handshake, so a tunnel that settles only now never carried it.
func FailedVPNs(i Box, tags []string, results []*URLTestResult) []*vpnauth.Status {
	failed := common.Filter(tags, func(tag string) bool {
		return slices.ContainsFunc(results, func(r *URLTestResult) bool { return r.Tag == tag && r.Error != nil })
	})
	return vpnauth.Collect(i.Context(), i.Context(), failed, 0)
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
		timeout: timeout,
		cold:    twice,
		run: func(ctx context.Context, tag string, via *route) *URLTestResult {
			client, closeClient := via.httpClient()
			defer closeClient()
			client.CheckRedirect = func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }
			duration, colo, err := urlTest(ctx, client, url, via.first)
			cold := duration
			if err == nil && twice {
				if again, againColo, againErr := urlTest(ctx, client, url, via.regular); againErr == nil {
					duration, colo = min(duration, again), cmp.Or(colo, againColo)
				}
			}
			if err == nil && colo == "" && traceColo {
				colo = traceCloudflareColo(ctx, client, via.regular)
			}
			return &URLTestResult{Duration: duration, Tag: tag, Error: err, Started: via.started, Finished: time.Now(), Colo: colo, cold: cold}
		},
		fail: func(tag string, err error, started time.Time) *URLTestResult {
			return &URLTestResult{Tag: tag, Error: err, Started: started, Finished: time.Now()}
		},
		failure: func(r *URLTestResult) *error { return &r.Error },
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
