package outline

import (
	"context"
	"errors"
	"fmt"
	"net"
	"slices"
	"strings"

	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/adapter/outbound"
	"github.com/sagernet/sing-box/common/dialer"
	"github.com/sagernet/sing-box/log"
	"github.com/sagernet/sing-box/option"
	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"
	"golang.getoutline.org/sdk/transport"
	"golang.getoutline.org/sdk/transport/shadowsocks"
)

// Outbound is the native outline outbound: a shadowsocks-compatible proxy
// whose transport stack is built from the Outline SDK on top of an N.Dialer.
type Outbound struct {
	outbound.Adapter

	streamDialer transport.StreamDialer
	packetConn   func(ctx context.Context) (net.PacketConn, error)
}

// NewOutbound creates the outbound with the dialer from options.DialerOptions.
func NewOutbound(ctx context.Context, router adapter.Router, logger log.ContextLogger, tag string, options OutlineOptions) (adapter.Outbound, error) {
	// Advanced mode lets the transport config own the endpoints, so the
	// server field is only meaningful for the basic remote-domain decision.
	remoteIsDomain := true
	if strings.TrimSpace(options.TransportConfig) == "" {
		remoteIsDomain = options.ServerIsDomain()
	}
	remoteDialer, err := dialer.New(ctx, options.DialerOptions, remoteIsDomain)
	if err != nil {
		return nil, err
	}
	return NewOutboundWithDialer(ctx, router, logger, tag, options, remoteDialer)
}

// NewOutboundWithDialer builds the outbound on top of the given N.Dialer. It
// is the single construction path, and the injected dialer lets tests verify
// that every socket goes through N.Dialer.
func NewOutboundWithDialer(ctx context.Context, router adapter.Router, logger log.ContextLogger, tag string, options OutlineOptions, remoteDialer N.Dialer) (adapter.Outbound, error) {
	bridge := &dialerBridge{dialer: remoteDialer}
	built, err := buildOutboundTransport(ctx, bridge, options)
	if err != nil {
		return nil, sanitizeError(err)
	}
	return &Outbound{
		Adapter:      outbound.NewAdapterWithDialerOptions(TypeOutline, tag, built.networks, options.DialerOptions),
		streamDialer: built.stream,
		packetConn:   built.packet,
	}, nil
}

// buildOutboundTransport compiles the transport eagerly so boxmain.Check
// catches invalid configs at construction time.
func buildOutboundTransport(ctx context.Context, bridge *dialerBridge, options OutlineOptions) (*builtNode, error) {
	if config := strings.TrimSpace(options.TransportConfig); config != "" {
		built, err := buildTransportConfig(ctx, bridge, config)
		if err != nil {
			return nil, sanitizeError(err)
		}
		if options.Network != "" {
			wanted, err := normalizeNetworkOptions(options.Network)
			if err != nil {
				return nil, sanitizeError(err)
			}
			intersected := make([]string, 0, len(wanted))
			for _, network := range wanted {
				if slices.Contains(built.networks, network) {
					intersected = append(intersected, network)
				}
			}
			if len(intersected) == 0 {
				return nil, fmt.Errorf("outline: transport_config enables networks %v but network options request %v; no common network", built.networks, wanted)
			}
			built.networks = intersected
			if !slices.Contains(intersected, "tcp") {
				built.stream = nil
			}
			if !slices.Contains(intersected, "udp") {
				built.packet = nil
			}
		}
		return built, nil
	}
	return buildBasicTransport(bridge, options)
}

// buildBasicTransport builds the basic mode: shadowsocks over the bridge
// dialer to options.Server:options.ServerPort.
func buildBasicTransport(bridge *dialerBridge, options OutlineOptions) (*builtNode, error) {
	if strings.TrimSpace(options.Server) == "" {
		return nil, errors.New("outline: server is required")
	}
	if options.ServerPort == 0 {
		return nil, errors.New("outline: server_port is required")
	}
	if strings.TrimSpace(options.Password) == "" {
		return nil, errors.New("outline: password is required")
	}
	key, err := shadowsocks.NewEncryptionKey(normalizeCipher(options.Method), options.Password)
	if err != nil {
		return nil, sanitizeError(fmt.Errorf("outline: invalid cipher or secret: %w", err))
	}
	prefix, err := decodeOutlinePrefix(options.Prefix)
	if err != nil {
		return nil, sanitizeError(err)
	}
	if len(prefix) > 0 {
		if err := validatePrefixLength(prefix, key); err != nil {
			return nil, sanitizeError(err)
		}
	}
	networks, err := normalizeNetworkOptions(options.Network)
	if err != nil {
		return nil, sanitizeError(err)
	}
	serverAddr := options.Build().String()

	built := &builtNode{networks: networks}
	if slices.Contains(networks, "tcp") {
		streamDialer, err := shadowsocks.NewStreamDialer(&transport.StreamDialerEndpoint{Dialer: bridge, Address: serverAddr}, key)
		if err != nil {
			return nil, sanitizeError(fmt.Errorf("outline: shadowsocks stream: %w", err))
		}
		if len(prefix) > 0 {
			streamDialer.SaltGenerator = shadowsocks.NewPrefixSaltGenerator(prefix)
		}
		built.stream = streamDialer
	}
	if slices.Contains(networks, "udp") {
		built.packet = func(ctx context.Context) (net.PacketConn, error) {
			raw, err := bridge.connectPacket(ctx, serverAddr)
			if err != nil {
				return nil, err
			}
			return wrapShadowsocksPacketConn(raw, key, prefix), nil
		}
	}
	return built, nil
}

// normalizeNetworkOptions validates the network list and orders it tcp,udp;
// the default enables both tcp and udp.
func normalizeNetworkOptions(list option.NetworkList) ([]string, error) {
	networks := list.Build()
	if len(networks) == 0 {
		return []string{"tcp", "udp"}, nil
	}
	wanted := make(map[string]bool, len(networks))
	for _, network := range networks {
		switch network {
		case "tcp", "udp":
			wanted[network] = true
		default:
			return nil, fmt.Errorf("outline: unsupported network %q", network)
		}
	}
	ordered := make([]string, 0, 2)
	for _, candidate := range []string{"tcp", "udp"} {
		if wanted[candidate] {
			ordered = append(ordered, candidate)
		}
	}
	return ordered, nil
}

// DialContext implements the N.Dialer contract for TCP (and connected UDP).
func (h *Outbound) DialContext(ctx context.Context, network string, destination M.Socksaddr) (net.Conn, error) {
	switch network {
	case N.NetworkTCP:
		if h.streamDialer == nil {
			return nil, errors.New("outline: network tcp is not enabled")
		}
		conn, err := h.streamDialer.DialStream(ctx, destination.String())
		if err != nil {
			return nil, sanitizeError(fmt.Errorf("outline: dial %s %s: %w", network, destination, err))
		}
		return conn, nil
	case N.NetworkUDP:
		if h.packetConn == nil {
			return nil, errors.New("outline: network udp is not enabled")
		}
		pc, err := h.packetConn(ctx)
		if err != nil {
			return nil, sanitizeError(fmt.Errorf("outline: dial %s %s: %w", network, destination, err))
		}
		remote, err := transport.MakeNetAddr(N.NetworkUDP, destination.String())
		if err != nil {
			pc.Close()
			return nil, err
		}
		return &datagramConn{pc: pc, remote: remote}, nil
	default:
		return nil, fmt.Errorf("outline: unsupported network %q", network)
	}
}

// ListenPacket implements the N.Dialer contract for UDP: the transport's own
// packet conn, so true Shadowsocks RFC1928 WriteTo/ReadFrom addresses survive
// end to end.
func (h *Outbound) ListenPacket(ctx context.Context, _ M.Socksaddr) (net.PacketConn, error) {
	if h.packetConn == nil {
		return nil, errors.New("outline: network udp is not enabled")
	}
	pc, err := h.packetConn(ctx)
	if err != nil {
		return nil, sanitizeError(err)
	}
	return pc, nil
}
