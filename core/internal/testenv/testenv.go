// Package testenv builds what a probe batch runs against: the running box, or a throwaway box plus the Xray instances it dials through.
package testenv

import (
	"cmp"
	"context"
	"net/netip"
	"sync"

	"ThroneCore/internal/probe"
	"ThroneCore/internal/xray"

	"github.com/sagernet/sing-box/option"
)

type Env[B probe.Box] struct {
	Box   B
	Tags  []string
	close func()
}

func (e *Env[B]) Close() {
	e.close()
}

// Measures the running box, through "proxy" when it has one, and owns nothing.
func Current[B probe.Box](box B, tags []string, useDefaultOutbound bool) *Env[B] {
	outTags := tags
	if _, exists := box.Outbound().Outbound("proxy"); exists {
		outTags = []string{"proxy"}
	} else {
		useDefaultOutbound = true
	}
	if useDefaultOutbound {
		outTags = []string{box.Outbound().Default().Tag()}
	}
	return &Env[B]{Box: box, Tags: outTags, close: func() {}}
}

type Request struct {
	NeedXray           bool
	XrayConfig         string
	XrayFullConfigs    []string
	XrayDNSStrategy    string
	Tags               []string
	UseDefaultOutbound bool
	BoxRunning         bool
}

// The cache files that test boxes have open. A second box on one file waits ten seconds for it and then fails to start.
var openCacheFiles sync.Map

// Takes away what the running box or another test box can hold; release frees the cache file again.
func isolate(options *option.Options, boxRunning bool) (release func()) {
	release = func() {}
	experimental := options.Experimental
	if experimental == nil {
		return release
	}
	// The API stays without its address: the core takes the Clash mode from it.
	if experimental.ClashAPI != nil {
		experimental.ClashAPI.ExternalController = ""
	}
	if experimental.V2RayAPI != nil {
		experimental.V2RayAPI.Listen = ""
	}
	if experimental.CacheFile == nil || !experimental.CacheFile.Enabled {
		return release
	}
	if !boxRunning {
		path := cmp.Or(experimental.CacheFile.Path, "cache.db")
		if _, open := openCacheFiles.LoadOrStore(path, true); !open {
			return func() { openCacheFiles.Delete(path) }
		}
	}
	experimental.CacheFile = nil
	return release
}

// The Xray instances start first and resolve through build's box, so build must publish its context between New and Start.
func Prepare[B probe.Box](request Request, egress func() (string, uint32),
	build func(publish func(context.Context), isolate func(*option.Options)) (B, func(), error)) (*Env[B], error) {
	var boxCtx xray.BoxContext
	prepare := xray.Preparer(egress, request.XrayDNSStrategy, boxCtx.Get)

	var cleanups []func()
	unwind := func() {
		for i := len(cleanups) - 1; i >= 0; i-- {
			cleanups[i]()
		}
	}

	if request.NeedXray {
		instance, err := xray.StartInstance(request.XrayConfig, prepare)
		if err != nil {
			return nil, err
		}
		cleanups = append(cleanups, func() { _ = instance.Close() })
	}

	fullXray, fullErrs := xray.StartInstances(request.XrayFullConfigs, prepare)
	cleanups = append(cleanups, func() { xray.CloseInstances(fullXray) })
	// A full config that did not start fails only the tags that dial through its bridge.
	failed := make(map[netip.AddrPort]error)
	for i, err := range fullErrs {
		if err == nil {
			continue
		}
		bridge, found := probe.FullConfigBridge(request.XrayFullConfigs[i])
		if !found {
			unwind()
			return nil, err
		}
		failed[bridge] = err
	}

	releaseCacheFile := func() {}
	box, closeBox, err := build(boxCtx.Publish, func(options *option.Options) {
		releaseCacheFile = isolate(options, request.BoxRunning)
	})
	if err != nil {
		releaseCacheFile()
		unwind()
		return nil, err
	}
	// Unwound last: the Xray instances resolve through this box.
	cleanups = append([]func(){releaseCacheFile, closeBox}, cleanups...)

	outTags := request.Tags
	if request.UseDefaultOutbound {
		outTags = []string{box.Outbound().Default().Tag()}
	}
	if len(failed) > 0 {
		failures, err := probe.MapXrayFailures(box, outTags, failed)
		if err != nil {
			unwind()
			return nil, err
		}
		failures.Register(box.Context())
	}
	return &Env[B]{Box: box, Tags: outTags, close: unwind}, nil
}
