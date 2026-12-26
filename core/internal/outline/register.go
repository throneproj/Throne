package outline

import (
	"github.com/sagernet/sing-box/adapter/outbound"
	"github.com/sagernet/sing-box/include"
)

func RegisterOutbound(registry *outbound.Registry) {
	outbound.Register[OutlineOptions](registry, TypeOutline, NewOutbound)
}

func OutboundRegistry() *outbound.Registry {
	registry := include.OutboundRegistry()
	RegisterOutbound(registry)
	return registry
}
