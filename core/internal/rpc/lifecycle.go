package rpc

import (
	"context"
	"fmt"
	"log"
	"runtime"
	"strings"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/boxmain"
	"ThroneCore/internal/probe"
	"ThroneCore/internal/process"
	"ThroneCore/internal/sysdns"
	"ThroneCore/internal/xray"

	"github.com/google/shlex"
	"github.com/sagernet/sing-box/option"
	E "github.com/sagernet/sing/common/exceptions"
)

func (s *server) Start(ctx context.Context, in *gen.LoadConfigReq) (out *gen.ErrorResp, _ error) {
	lifecycleMu.Lock()
	defer lifecycleMu.Unlock()

	// Ahead of the cleanup below, which would take down the running box.
	if currentBox() != nil {
		return &gen.ErrorResp{Error: To("instance already started")}, nil
	}

	var err error
	started := false

	defer func() {
		out = &gen.ErrorResp{}
		if err != nil {
			out.Error = To(err.Error())
		}
		// Not tied to err: a malformed config can panic below, which the dispatcher recovers.
		if !started {
			stopInstance()
		}
	}()

	if debugLog {
		// A start can contain private keys and one-session Defguard PSKs.
		log.Printf("Start: sing-box config %d bytes, Xray config %d bytes", len(in.GetCoreConfig()), len(in.GetXrayConfig()))
	}

	if *in.NeedExtraProcess {
		args, e := shlex.Split(in.GetExtraProcessArgs())
		if e != nil {
			err = E.Cause(e, "Failed to parse args")
			return
		}
		var extraConfPath, extraCleanupPath string
		if in.ExtraProcessConf != nil {
			extraConfPath, extraCleanupPath, e = process.CreateExtraConfig(*in.ExtraProcessConf)
			if e != nil {
				err = E.Cause(e, "Failed to create extra.conf")
				return
			}
			for idx, arg := range args {
				if strings.Contains(arg, "%s") {
					args[idx] = fmt.Sprintf(arg, extraConfPath)
					break
				}
			}
		}

		extraProcess = process.NewProcess(*in.ExtraProcessPath, args, *in.ExtraNoOut)
		extraProcess.SetCleanupPath(extraCleanupPath)
		err = extraProcess.Start()
		if err != nil {
			return
		}
	}

	autoRedirectMark.Store(autoRedirectMarkFor([]byte(in.GetCoreConfig())))

	stack := new(xray.Stack)
	setXrayStack(stack)
	if err = stack.Start(xray.StackOptions{
		NeedXray:    *in.NeedXray,
		Config:      in.GetXrayConfig(),
		Lazy:        in.GetXrayLazyStart(),
		Idle:        time.Duration(in.GetXrayIdleSeconds()) * time.Second,
		FullConfigs: in.GetXrayFullConfigs(),
		FullIdle:    time.Duration(in.GetXrayFullIdleSeconds()) * time.Second,
		DNSStrategy: in.GetXrayOutboundDnsStrategy(),
		Egress:      currentEgress,
	}); err != nil {
		return
	}

	// A macOS Tun whose system resolver cannot be pointed at it would start with every lookup scoped past it.
	systemDNS := runtime.GOOS == "darwin" && in.GetTunIpv4Cidr() != ""
	if systemDNS {
		if e := sysdns.Prepare(); e != nil {
			err = E.Cause(e, "set up the system DNS")
			return
		}
	}

	var routeRules []option.Rule
	var probeRoutes probe.XrayProbeRoutes
	box, cancel, err := boxmain.Create([]byte(*in.CoreConfig), stack.PublishBoxContext, func(options *option.Options) {
		if options.Route != nil {
			routeRules = options.Route.Rules
		}
		if systemDNS {
			sysdns.AdjustInbound(options)
		}
		probeRoutes = probe.CollectXrayProbeRoutes(options, in.GetXrayConfig(), in.GetXrayFullConfigs())
	})
	if err != nil {
		return
	}
	probeRoutes.Register(box.Context())
	setBoxInstance(box, cancel, routeRules)

	if systemDNS {
		if e := sysdns.Apply(box.Network().InterfaceMonitor()); e != nil {
			err = E.Cause(e, "set the system DNS")
			return
		}
	}

	if in.GetTunIpv4Cidr() != "" {
		stopEgressForwardingWatch = watchEgressForwarding(box.Network())
	}

	started = true
	return
}

func (s *server) Stop(ctx context.Context, in *gen.EmptyReq) (*gen.ErrorResp, error) {
	lifecycleMu.Lock()
	defer lifecycleMu.Unlock()
	stopInstance()
	return &gen.ErrorResp{}, nil
}

// Takes down whatever is up, also without a box: a start can end half-way, and no lost instance may keep the system DNS.
func stopInstance() {
	// Before the box closes, so the system resolver never points at a listener that is already gone.
	sysdns.Release()

	if stopEgressForwardingWatch != nil {
		stopEgressForwardingWatch()
		stopEgressForwardingWatch = nil
	}

	if box, cancel := currentInstance(); box != nil {
		// Unpublished first, so a poll mid-teardown sees no instance rather than a dying one.
		setBoxInstance(nil, nil, nil)
		box.CloseWithTimeout(cancel, time.Second*2, log.Println, true)
	}

	if extraProcess != nil {
		extraProcess.Stop()
		extraProcess = nil
	}

	closeXray()
	// The Tun and its nftables rules went down with the box, so later test instances must not carry the exemption mark.
	autoRedirectMark.Store(0)
}

func (s *server) CheckConfig(ctx context.Context, in *gen.LoadConfigReq) (out *gen.ErrorResp, _ error) {
	out = &gen.ErrorResp{}
	// boxmain.Check can panic on malformed configs; unrecovered it reaches main()'s os.Exit(0) and kills the core.
	defer func() {
		if r := recover(); r != nil {
			buf := make([]byte, 4096)
			n := runtime.Stack(buf, false)
			log.Printf("CheckConfig panic: %v\n%s", r, buf[:n])
			out.Error = To(fmt.Sprintf("CheckConfig panic: %v", r))
		}
	}()
	if in.GetNeedXray() {
		if err := xray.CheckXrayConfig(in.GetXrayConfig()); err != nil {
			out.Error = To(err.Error())
		}
		return
	}
	err := boxmain.Check([]byte(*in.CoreConfig))
	if err != nil {
		out.Error = To(err.Error())
	}
	return
}
