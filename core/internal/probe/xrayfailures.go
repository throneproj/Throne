package probe

import (
	"context"
	"net/netip"

	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing/service"
)

// XrayFailures holds, per tested tag, why an Xray full config its chain dials did not start.
type XrayFailures map[string]error

func (failures XrayFailures) Register(ctx context.Context) {
	if len(failures) > 0 {
		service.MustRegister(ctx, failures)
	}
}

// FullConfigBridge is the loopback socks inbound in front of an Xray full config.
func FullConfigBridge(xrayConfig string) (netip.AddrPort, bool) {
	bridges := make(map[netip.AddrPort]xrayProbeRoute)
	collectBridges(bridges, xrayConfig)
	for _, route := range bridges {
		if route.fullConfigBridge.IsValid() {
			return route.fullConfigBridge, true
		}
	}
	return netip.AddrPort{}, false
}

// MapXrayFailures fails each tag whose chain dials a bridge in failed; it needs the routes CollectXrayProbeRoutes
// registered. A failed config no tag dials is returned as the error, so it is not lost.
func MapXrayFailures(i Box, tags []string, failed map[netip.AddrPort]error) (XrayFailures, error) {
	routes := service.FromContext[XrayProbeRoutes](i.Context())
	failures := make(XrayFailures)
	reached := make(map[netip.AddrPort]bool, len(failed))
	for _, tag := range tags {
		walkChain(i, tag, func(hop string, _ adapter.Outbound) {
			bridge := routes[hop].fullConfigBridge
			if err, found := failed[bridge]; found {
				reached[bridge] = true
				if failures[tag] == nil {
					failures[tag] = err
				}
			}
		})
	}
	for bridge, err := range failed {
		if !reached[bridge] {
			return nil, err
		}
	}
	return failures, nil
}
