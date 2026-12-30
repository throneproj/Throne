package boxmain

import (
	"github.com/sagernet/sing-box/option"
)

// Sing-tun derives a Wintun adapter's GUID from its interface name, so a leftover device from a previous
// core keeps the name blocked. Drop such leftovers before the box is built; see cleanupStaleWintunAdapter.
func cleanupStaleWintunAdapters(options *option.Options) {
	for _, inbound := range options.Inbounds {
		tunOptions, isTun := inbound.Options.(*option.TunInboundOptions)
		if !isTun || tunOptions.InterfaceName == "" {
			continue
		}
		cleanupStaleWintunAdapter(tunOptions.InterfaceName)
	}
}
