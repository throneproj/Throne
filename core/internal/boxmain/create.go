package boxmain

import (
	"context"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	box "github.com/sagernet/sing-box"
	C "github.com/sagernet/sing-box/constant"
	"github.com/sagernet/sing-box/log"
	"github.com/sagernet/sing-box/option"
	E "github.com/sagernet/sing/common/exceptions"
	"github.com/sagernet/sing/common/json"
)

const (
	tailscaleStateDirectory    = "tailscale"
	tailscaleTaildropDirectory = "Taildrop"
	netbirdStateDirectory      = "netbird"
)

func parseConfig(ctx context.Context, configContent []byte) (*option.Options, error) {
	options, err := json.UnmarshalExtendedContext[option.Options](ctx, configContent)
	if err != nil {
		return nil, E.Cause(err, "decode config at ", string(configContent))
	}
	return &options, nil
}

// Fixed so that a config cannot point a node's state or received files at an arbitrary folder; received files stay shared.
func pinNodeDirectories(options *option.Options) {
	for _, endpoint := range options.Endpoints {
		switch endpointOptions := endpoint.Options.(type) {
		case *option.TailscaleEndpointOptions:
			endpointOptions.StateDirectory = profileStateDirectory(tailscaleStateDirectory, endpointOptions.StateDirectory)
			endpointOptions.TaildropDirectory = tailscaleTaildropDirectory
		case *option.NetBirdEndpointOptions:
			endpointOptions.StateDirectory = profileStateDirectory(netbirdStateDirectory, endpointOptions.StateDirectory)
		}
	}
}

// Keeps <root>/<profile id> in canonical decimal: no separator, traversal or second spelling of one folder. Otherwise root.
func profileStateDirectory(root string, directory string) string {
	id, found := strings.CutPrefix(directory, root+"/")
	if !found {
		return root
	}
	value, err := strconv.ParseUint(id, 10, 31)
	if err != nil || strconv.FormatUint(value, 10) != id {
		return root
	}
	return directory
}

// Otherwise sing-box serves pprof on debug.listen and applies the config's GC and memory limits to this whole process.
func dropDebugOptions(options *option.Options) {
	if options.Experimental != nil {
		options.Experimental.Debug = nil
	}
}

// onCreated gets the box's context between New and Start: the Xray sidecars start first and resolve through this box.
func Create(configContent []byte, onCreated func(context.Context), adjust ...func(*option.Options)) (*Box, context.CancelFunc, error) {
	// Fresh context per call: concurrent boxes sharing one service.Registry clobber each other's OutboundManager.
	ctx := newBoxContext()
	options, err := parseConfig(ctx, configContent)
	if err != nil {
		return nil, nil, err
	}
	pinNodeDirectories(options)
	dropDebugOptions(options)
	if disableColor {
		if options.Log == nil {
			options.Log = &option.LogOptions{}
		}
		options.Log.DisableColor = true
	}
	for _, fn := range adjust {
		fn(options)
	}
	cleanupStaleWintunAdapters(options)
	ctx, cancel := context.WithCancel(ctx)
	instance, err := box.New(box.Options{
		Context: ctx,
		Options: *options,
	})
	if err != nil {
		cancel()
		return nil, nil, E.Cause(err, "create service")
	}
	if onCreated != nil {
		onCreated(ctx)
	}

	osSignals := make(chan os.Signal, 1)
	signal.Notify(osSignals, os.Interrupt, syscall.SIGTERM, syscall.SIGHUP)
	defer func() {
		signal.Stop(osSignals)
		close(osSignals)
	}()
	startCtx, finishStart := context.WithCancel(context.Background())
	go func() {
		_, loaded := <-osSignals
		if loaded {
			cancel()
			closeMonitor(startCtx)
		}
	}()
	err = instance.Start()
	finishStart()
	if err != nil {
		cancel()
		return nil, nil, E.Cause(err, "start service")
	}
	return &Box{Box: instance, ctx: ctx}, cancel, nil
}

func closeMonitor(ctx context.Context) {
	time.Sleep(C.StopTimeout)
	select {
	case <-ctx.Done():
		return
	default:
	}
	log.Fatal("sing-box did not close!")
}
