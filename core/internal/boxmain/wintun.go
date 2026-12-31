package boxmain

import (
	"github.com/sagernet/sing-box/option"
)

// sing-tun derives the adapter's GUID from its name, so what a crashed core left behind blocks the next start.
func cleanupStaleWintunAdapters(options *option.Options) {
	for _, inbound := range options.Inbounds {
		tunOptions, isTun := inbound.Options.(*option.TunInboundOptions)
		if !isTun || tunOptions.InterfaceName == "" {
			continue
		}
		cleanupStaleWintunAdapter(tunOptions.InterfaceName)
	}
}
