package probe

import (
	"context"
	"time"

	"ThroneCore/internal/servicecheck"
)

var ServiceReporter resultBuffer[ServiceTestResult]

type ServiceTestResult struct {
	Result servicecheck.Result
	Tag    string
	Error  error
}

const (
	defaultServiceConcurrency = 4
	maxServiceConcurrency     = 8
	// Bounds one exit even when every request runs into its own timeout; the GUI allows 200 s a round.
	serviceTestBudget = 3 * time.Minute
)

// BatchServiceTest runs the checks through each tag. Each check gets its own session and an exit runs
// its checks side by side, about what one browser opening a few tabs would send.
func BatchServiceTest(ctx context.Context, i Box, outboundTags []string, maxConcurrency int, cold bool, defs *servicecheck.Definitions, timeout time.Duration, options servicecheck.Options) []*ServiceTestResult {
	if timeout <= 0 {
		timeout = servicecheck.DefaultRequestTimeout
	}
	if maxConcurrency <= 0 || maxConcurrency > maxServiceConcurrency {
		maxConcurrency = defaultServiceConcurrency
	}
	results := runBatch(ctx, i, outboundTags, maxConcurrency, batchProbe[ServiceTestResult]{
		timeout: timeout,
		cold:    cold,
		run: func(ctx context.Context, tag string, via *route) *ServiceTestResult {
			runCtx, cancel := context.WithTimeout(ctx, serviceTestBudget)
			defer cancel()
			client := &servicecheck.Client{
				Dial:         via.dial,
				Timeout:      via.regular,
				FirstTimeout: via.first,
				Context:      runCtx,
			}
			result, err := servicecheck.Run(runCtx, defs, client, options)
			if err != nil {
				return &ServiceTestResult{Tag: tag, Error: err}
			}
			return &ServiceTestResult{Result: result, Tag: tag}
		},
		fail: func(tag string, err error, _ time.Time) *ServiceTestResult {
			return &ServiceTestResult{Tag: tag, Error: err}
		},
		failure: func(r *ServiceTestResult) *error { return &r.Error },
		publish: ServiceReporter.AddResult,
	})
	ServiceReporter.Reclaim(results)
	return results
}
