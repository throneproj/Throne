//go:build !linux

package mobile

import "github.com/sagernet/sing-box/adapter/inbound"

func registerRootTProxy(registry *inbound.Registry, platform PlatformInterface) {
}
