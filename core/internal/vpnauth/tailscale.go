package vpnauth

import (
	"context"
	"net/netip"

	"github.com/sagernet/sing-box/adapter"
)

// The one id of every Tailscale sign-in: a sign-in keeps it while an expired link is replaced. The desktop knows it too.
const tailscaleLoginID = "tailscale-login"

// sing-tailscale's State constants; its package is not in every build that has this one.
const (
	tailscaleNeedsLogin       = "NeedsLogin"
	tailscaleNeedsMachineAuth = "NeedsMachineAuth"
	tailscaleNeedsTailnetLock = "NeedsTailnetLock"
	tailscaleRunning          = "Running"
	tailscaleStopped          = "Stopped"
)

type tailscaleSource struct {
	endpoint adapter.TailscaleEndpoint
}

func (s tailscaleSource) snapshot(tag string) *Status {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	var current *adapter.TailscaleEndpointStatus
	_ = s.endpoint.SubscribeTailscaleStatus(ctx, func(status *adapter.TailscaleEndpointStatus) {
		current = status
		cancel()
	})
	return tailscaleStatusOf(tag, current)
}

func (s tailscaleSource) updated(ctx context.Context) <-chan struct{} {
	updated := make(chan struct{})
	subscribed := make(chan struct{})
	go func() {
		defer close(updated)
		ctx, cancel := context.WithCancel(ctx)
		defer cancel()
		first := true
		_ = s.endpoint.SubscribeTailscaleStatus(ctx, func(*adapter.TailscaleEndpointStatus) {
			if !first {
				cancel()
				return
			}
			first = false
			close(subscribed)
		})
		if first {
			close(subscribed)
		}
	}()
	// The first call carries the current status, so a change after this return is the one that closes updated.
	<-subscribed
	return updated
}

func tailscaleStatusOf(tag string, status *adapter.TailscaleEndpointStatus) *Status {
	out := &Status{Tag: tag, State: adapter.VPNStateConnecting}
	if status == nil {
		return out
	}
	switch status.BackendState {
	case tailscaleNeedsLogin:
		out.State = adapter.VPNStateAuthPending
		out.Challenge = &Challenge{EndpointTag: tag, ID: tailscaleLoginID, Kind: KindLogin, URL: status.AuthURL}
	case tailscaleNeedsMachineAuth:
		out.State = adapter.VPNStateAuthPending
		out.Error = "an admin of the tailnet has to approve this device"
	case tailscaleNeedsTailnetLock:
		out.State = adapter.VPNStateAuthPending
		out.Error = "the tailnet is locked and has to sign this device first"
	case tailscaleStopped:
		out.State = adapter.VPNStateSuspended
	case tailscaleRunning:
		if status.Self == nil || !status.Self.Online {
			return out
		}
		out.State = adapter.VPNStateConnected
		out.Connected = true
		for _, ip := range status.Self.TailscaleIPs {
			address, err := netip.ParseAddr(ip)
			if err != nil {
				continue
			}
			prefix := netip.PrefixFrom(address, address.BitLen()).String()
			if address.Is4() {
				out.IPv4 = append(out.IPv4, prefix)
			} else {
				out.IPv6 = append(out.IPv6, prefix)
			}
		}
		if status.MagicDNSSuffix != "" {
			out.SearchDomains = []string{status.MagicDNSSuffix}
		}
	}
	return out
}
