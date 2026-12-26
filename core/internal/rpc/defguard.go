package rpc

import (
	"context"
	"crypto/rand"
	"crypto/subtle"
	"encoding/hex"
	"errors"
	"io"
	"log"
	"net"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/boxmain"
	"ThroneCore/internal/defguard"
	"ThroneCore/internal/resolve"

	"github.com/miekg/dns"
	"github.com/sagernet/sing-box/adapter"
	C "github.com/sagernet/sing-box/constant"
	"github.com/sagernet/sing-box/option"
	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"
)

// Only the core can open sockets under the kill switch. Give the unprivileged
// helper one connection to this Edge, without giving it a general proxy or
// moving its HTTP client, TLS verification or credentials into the core.
func (s *server) PrepareDefguardEdge(_ context.Context, in *gen.DefguardEdgeRequest) (*gen.DefguardEdgeResponse, error) {
	address, err := defguard.EdgeAddress(in.GetOperation(), in.GetProxyUrl())
	if err != nil {
		return nil, err
	}
	box := currentBox()
	if box == nil && in.GetProbeConfig() == "" {
		return nil, errInstanceNotRunning
	}
	listener, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return nil, errors.New("cannot reserve a local Defguard connection")
	}
	var secret [32]byte
	rand.Read(secret[:])
	token := hex.EncodeToString(secret[:])
	port := int32(listener.Addr().(*net.TCPAddr).Port)
	go serveDefguardEdge(listener, token, M.ParseSocksaddr(address), box, in.GetProbeConfig())
	return &gen.DefguardEdgeResponse{Port: &port, Token: &token}, nil
}

func serveDefguardEdge(listener *net.TCPListener, token string, dest M.Socksaddr, box *boxmain.Box, probe string) {
	// Box creation happens after dispatch has returned. A malformed probe
	// must not crash the core or put its configuration in the log.
	defer func() {
		if recover() != nil {
			log.Print("Defguard: failed to set up the Edge connection")
		}
	}()
	defer listener.Close()
	until := time.Now().Add(5 * time.Second)
	if listener.SetDeadline(until) != nil {
		return
	}
	for time.Now().Before(until) {
		conn, err := listener.AcceptTCP()
		if err != nil {
			return
		}
		var presented [64]byte
		if conn.SetReadDeadline(time.Now().Add(time.Second)) != nil {
			conn.Close()
			return
		}
		if _, err = io.ReadFull(conn, presented[:]); err != nil || subtle.ConstantTimeCompare(presented[:], []byte(token)) != 1 {
			conn.Close()
			continue
		}
		listener.Close()
		defer conn.Close()
		// No DNS, network or profile setup before the helper proves possession.
		if time.Now().After(until) || currentBox() != box || conn.SetDeadline(time.Now().Add(35*time.Second)) != nil {
			return
		}
		if box == nil {
			var cancel context.CancelFunc
			box, cancel, err = boxmain.Create([]byte(probe), nil, edgeDNSOnly)
			if err != nil {
				return
			}
			defer box.CloseWithTimeout(cancel, 2*time.Second, log.Println, false)
			if currentBox() != nil {
				return
			}
		}
		routeDefguardEdge(box, conn, dest)
		return
	}
}

// Keep the probe's DNS settings (including underlying DNS on systems using
// resolved). Never start listeners, background services or other profiles.
func edgeDNSOnly(opts *option.Options) {
	route := &option.RouteOptions{DefaultDomainResolver: &option.DomainResolveOptions{Server: resolve.DirectDNSTag}}
	if opts.Route != nil {
		route.AutoDetectInterface = opts.Route.AutoDetectInterface
		if resolver := opts.Route.DefaultDomainResolver; resolver != nil && resolver.Server == resolve.DirectDNSTag {
			route.DefaultDomainResolver = resolver
		}
	}
	// The default outbound resolver pins a single transport, skipping the
	// DNS rules generated for a list of direct servers. Resolve through
	// those rules before dialing Edge, keeping the configured IP strategy.
	if prepareEdgeDNSRace(opts.DNS) {
		route.Rules = []option.Rule{{
			Type: C.RuleTypeDefault,
			DefaultOptions: option.DefaultRule{RuleAction: option.RuleAction{
				Action:         C.RuleActionTypeResolve,
				ResolveOptions: option.RouteActionResolve{Strategy: route.DefaultDomainResolver.Strategy},
			}},
		}}
	}
	*opts = option.Options{
		Log:         &option.LogOptions{Disabled: true},
		DNS:         opts.DNS,
		Certificate: opts.Certificate,
		Route:       route,
		Outbounds:   []option.Outbound{{Type: C.TypeDirect, Tag: "direct", Options: &option.DirectOutboundOptions{}}},
	}
}

// The desktop probe puts NOERROR rules before NXDOMAIN rules. Keep racing
// positive answers, but make the negative rules wait for that race to finish.
// Only this temporary box is adjusted, never the running profile.
func prepareEdgeDNSRace(options *option.DNSOptions) bool {
	if options == nil {
		return false
	}
	direct := false
	for i := range options.Rules {
		rule := &options.Rules[i].DefaultOptions
		if rule.Action == C.RuleActionTypeEvaluate && rule.EvaluateOptions.Server == resolve.DirectDNSTag {
			direct = true
		}
		if direct && rule.Action == C.RuleActionTypeRespond && rule.ResponseRcode.Build() == dns.RcodeNameError {
			rule.Race = false
		}
	}
	return direct
}

func routeDefguardEdge(box *boxmain.Box, conn net.Conn, dest M.Socksaddr) {
	metadata := adapter.InboundContext{Source: M.SocksaddrFromNet(conn.RemoteAddr()), Destination: dest}
	// A live profile retains its routing rules, including explicit rejections.
	for _, inbound := range box.Inbound().Inbounds() {
		if inbound.Type() == C.TypeMixed || inbound.Type() == C.TypeTun {
			metadata.Inbound, metadata.InboundType = inbound.Tag(), inbound.Type()
			if inbound.Type() == C.TypeMixed {
				break
			}
		}
	}
	ctx, cancel := context.WithTimeout(box.Context(), 35*time.Second)
	defer cancel()
	done := make(chan struct{})
	box.Router().RouteConnectionEx(ctx, conn, metadata, N.OnceClose(func(error) { close(done) }))
	select {
	case <-done:
	case <-ctx.Done():
	}
}
