package probe

import (
	"cmp"
	"context"
	"fmt"
	"io"
	"net/http"
	"slices"
	"sync"
	"time"

	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing/service"
)

// Some networks let about 16 KB through from a server and then freeze the connection, which a URL test never reaches.
const (
	stallLoadSize = 32 * 1024
	stallSilence  = 3 * time.Second
	// Without data for this long, the first address has the second one tried as well.
	stallPatience = 1500 * time.Millisecond
	// For a whole batch; the GUI's deadline for a URL test counts on it.
	stallTimeout = 15 * time.Second
)

var stallURLs = [2]string{
	"http://speed.cloudflare.com/__down?bytes=32768",
	"http://ajax.googleapis.com/ajax/libs/jquery/3.7.1/jquery.min.js",
}

// checkStalls marks the passed servers that freeze under load, fastest first, as far as the time allows. It follows the
// whole batch, whose timed requests the loads would slow down.
func checkStalls(ctx context.Context, i Box, results []*URLTestResult) {
	ctx, cancel := context.WithTimeout(ctx, stallTimeout)
	defer cancel()
	outbounds := service.FromContext[adapter.OutboundManager](i.Context())
	batch := &stallBatch{}
	batch.waiting = slices.DeleteFunc(slices.Clone(results), func(r *URLTestResult) bool { return r.Error != nil })
	slices.SortStableFunc(batch.waiting, func(a, b *URLTestResult) int { return cmp.Compare(a.Duration, b.Duration) })
	batch.check = func(result *URLTestResult) {
		check := &stallCheck{batch: batch, cold: result.cold}
		defer batch.leave(check)
		outbound, found := outbounds.Outbound(result.Tag)
		if !found {
			return
		}
		client, closeClient := openRoute(ctx, i, result.Tag, outbound).httpClient()
		defer closeClient()
		check.client = client
		result.Stalled = check.run(ctx)
		result.Finished = time.Now()
	}
	batch.startLocked()
	batch.running.Wait()
}

// stallBatch loads from as many servers at once as the link has room for, and tells a silent server from a crowded link.
type stallBatch struct {
	check   func(*URLTestResult)
	running sync.WaitGroup

	access  sync.Mutex
	waiting []*URLTestResult
	loading int
	// When the loads last came in at 8 KB/s or more, and when the latest one served had begun.
	busyAt, servedAt time.Time
	windowAt         time.Time
	windowBytes      int
}

func (b *stallBatch) startLocked() {
	if len(b.waiting) == 0 || b.loading >= MaxConcurrentTests {
		return
	}
	result := b.waiting[0]
	b.waiting = b.waiting[1:]
	b.loading++
	b.running.Go(func() { b.check(result) })
}

// leave gives up the place of a check that is over or silent. A slow one may leave its data on the link, so another
// check only follows once nothing else loads.
func (b *stallBatch) leave(c *stallCheck) {
	b.access.Lock()
	defer b.access.Unlock()
	if c.left {
		return
	}
	c.left = true
	b.loading--
	if c.quick || b.loading == 0 {
		b.startLocked()
	}
}

type stallCheck struct {
	batch  *stallBatch
	client *http.Client
	// What a new connection to the server took to answer.
	cold time.Duration

	// Guarded by batch.access.
	lastData time.Time
	answered bool
	quick    bool
	left     bool
}

// run reports whether both addresses went silent; one that delivers, or refuses, is enough not to convict.
func (c *stallCheck) run(ctx context.Context) bool {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	ticker := time.NewTicker(100 * time.Millisecond)
	defer ticker.Stop()
	ended := make(chan struct{}, len(stallURLs))
	c.load(ctx, stallURLs[0], ended)
	for second := false; ; {
		select {
		case <-ended:
			return false
		case <-ctx.Done():
			return false
		case <-ticker.C:
		}
		c.batch.access.Lock()
		idle, quick, answered := time.Since(c.lastData), c.quick, c.answered
		// Whatever was sent before would have arrived: a load begun later was served, or the link has been free.
		hadRoom := c.batch.servedAt.After(c.lastData) || time.Since(c.batch.busyAt) >= stallSilence
		c.batch.access.Unlock()
		if quick && idle >= 500*time.Millisecond {
			c.batch.leave(c)
		}
		switch {
		case !second && idle >= stallPatience:
			second = true
			c.load(ctx, stallURLs[1], ended)
		case second && idle >= max(stallSilence, c.cold) && hadRoom:
			return answered || c.dropsData(ctx)
		}
	}
}

// load signals ended once it is over, whether it got its data, an error or a refusal.
func (c *stallCheck) load(ctx context.Context, url string, ended chan<- struct{}) {
	begin := time.Now()
	due := begin.Add(c.cold)
	c.batch.access.Lock()
	c.lastData = due
	c.batch.access.Unlock()
	go func() {
		defer func() { ended <- struct{}{} }()
		resp, err := c.request(ctx, "GET", url)
		if err != nil {
			return
		}
		defer resp.Body.Close()
		if resp.StatusCode != http.StatusOK && resp.StatusCode != http.StatusPartialContent {
			return
		}
		total := 0
		_, _ = io.CopyN(writerFunc(func(p []byte) (int, error) {
			total += len(p)
			c.received(len(p), total, begin, due)
			return len(p), nil
		}), resp.Body, stallLoadSize)
	}()
}

func (c *stallCheck) received(n, total int, begin, due time.Time) {
	b := c.batch
	b.access.Lock()
	defer b.access.Unlock()
	now := time.Now()
	c.answered = true
	if now.After(c.lastData) {
		c.lastData = now
	}
	if begin.After(b.servedAt) {
		b.servedAt = begin
	}
	if now.Sub(b.windowAt) > 500*time.Millisecond {
		b.windowAt, b.windowBytes = now, 0
	}
	if b.windowBytes += n; b.windowBytes >= 4*1024 {
		b.busyAt = now
	}
	if !c.quick && total >= stallLoadSize/4 && now.Sub(due) < 300*time.Millisecond {
		c.quick = true
		if b.loading > 0 { // else the batch may be over
			b.startLocked()
		}
	}
}

// dropsData tells a server that loses large packets from one that cannot reach the addresses.
func (c *stallCheck) dropsData(ctx context.Context) bool {
	ctx, cancel := context.WithTimeout(ctx, stallSilence+c.cold)
	defer cancel()
	resp, err := c.request(ctx, "HEAD", stallURLs[1])
	if err != nil {
		return false
	}
	resp.Body.Close()
	c.batch.access.Lock()
	defer c.batch.access.Unlock()
	return !c.answered
}

func (c *stallCheck) request(ctx context.Context, method, url string) (*http.Response, error) {
	req, err := http.NewRequestWithContext(ctx, method, url, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Accept-Encoding", "identity")
	req.Header.Set("Range", fmt.Sprintf("bytes=0-%d", stallLoadSize-1))
	return c.client.Do(req)
}

type writerFunc func(p []byte) (int, error)

func (f writerFunc) Write(p []byte) (int, error) { return f(p) }
