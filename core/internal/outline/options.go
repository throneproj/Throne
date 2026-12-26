package outline

import (
	"github.com/sagernet/sing-box/option"
)

const TypeOutline = "outline"

type OutlineOptions struct {
	option.DialerOptions
	option.ServerOptions

	Method          string             `json:"method,omitempty"`
	Password        string             `json:"password,omitempty"`
	Prefix          string             `json:"prefix,omitempty"`
	Network         option.NetworkList `json:"network,omitempty"`
	TransportConfig string             `json:"transport_config,omitempty"`
}
