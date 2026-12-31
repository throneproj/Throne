// Package vpnauth reads the openvpn/openconnect/ikev2/sstp/tailscale/netbird endpoints of a started box and answers the
// sign-in challenges openvpn, openconnect and netbird park on, for the desktop's VPN status RPCs and the mobile instance
// alike. Tailscale's sign-in is only shown: its control server ends it.
// JSON keys follow libcore.proto.
package vpnauth

import (
	"context"
	"net/netip"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/sagernet/sing-box/adapter"
	C "github.com/sagernet/sing-box/constant"
	E "github.com/sagernet/sing/common/exceptions"
	"github.com/sagernet/sing/service"
)

const StateError = adapter.VPNStateError

// sing-openvpn and sing-openconnect ErrAuthenticationFailed, sing-ikev2 ErrClientAuthenticationFailed, sing-sstp
// ErrAuthenticationFailed.
var authFailureTexts = []string{"authentication failed", "IKEv2 client authentication failed", "PPP authentication failed"}

// OpenVPN's kinds are rebuilt from its form, which the GUI prompts for in its own way; form and browser are openconnect's
// shapes, login is netbird's and tailscale's.
const (
	KindCredentials = "credentials"
	KindSecret      = "secret"
	KindMessage     = "message"
	KindOpenURL     = "open-url"
	KindForm        = "form"
	KindBrowser     = "browser"
	KindLogin       = "login"
)

type Choice struct {
	Value string `json:"value,omitempty"`
	Label string `json:"label,omitempty"`
}

type Field struct {
	SubmissionKey string `json:"submission_key,omitempty"`
	Name          string `json:"name,omitempty"`
	Label         string `json:"label,omitempty"`
	// text | password | select | hidden
	Kind    string   `json:"kind,omitempty"`
	Value   string   `json:"value,omitempty"`
	Options []Choice `json:"options,omitempty"`
}

// Challenge is an endpoint parked waiting for a human; nothing moves until Submit or Cancel.
type Challenge struct {
	EndpointTag string `json:"endpoint_tag"`
	ID          string `json:"id"`
	// openvpn: credentials|secret|message|open-url   openconnect: form|browser   netbird, tailscale: login
	Kind     string `json:"kind,omitempty"`
	Username string `json:"username,omitempty"`
	Message  string `json:"message,omitempty"`
	Banner   string `json:"banner,omitempty"`
	Error    string `json:"error,omitempty"`
	// login: changes while the challenge lasts, and is empty once a device code has expired.
	URL string `json:"url,omitempty"`
	// login: the device code to confirm at URL.
	UserCode string `json:"user_code,omitempty"`
	// false => the answer is a secret and must be masked.
	Echo bool `json:"echo,omitempty"`
	// Unix seconds, 0 = none.
	Deadline int64   `json:"deadline,omitempty"`
	Fields   []Field `json:"fields,omitempty"`
}

// Status is one VPN endpoint's tunnel state; the tunnel fields are present only while it has one.
type Status struct {
	Tag string `json:"tag"`
	// connecting | auth-pending | connected | error
	State     string `json:"state,omitempty"`
	Error     string `json:"error,omitempty"`
	Connected bool   `json:"connected"`
	// Error is a rejected login; neither core prompts for config-supplied credentials.
	AuthFailed     bool     `json:"auth_failed,omitempty"`
	IPv4           []string `json:"ipv4,omitempty"`
	IPv6           []string `json:"ipv6,omitempty"`
	DNS            []string `json:"dns,omitempty"`
	MTU            int32    `json:"mtu,omitempty"`
	ConnectedSince int64    `json:"connected_since,omitempty"`
	Server         string   `json:"server,omitempty"`
	// openvpn: tunnel network; openconnect, ikev2: transport.
	Network        string     `json:"network,omitempty"`
	Routes         []string   `json:"routes,omitempty"`
	ExcludedRoutes []string   `json:"excluded_routes,omitempty"`
	SearchDomains  []string   `json:"search_domains,omitempty"`
	Cipher         string     `json:"cipher,omitempty"`
	Challenge      *Challenge `json:"challenge,omitempty"`
}

// Answer to a challenge: openvpn reads username/password/secret, openconnect form_values keyed by submission_key. An
// empty answer acknowledges, and asks netbird for a new device code.
type Answer struct {
	Username   string            `json:"username,omitempty"`
	Password   string            `json:"password,omitempty"`
	Secret     string            `json:"secret,omitempty"`
	FormValues map[string]string `json:"form_values,omitempty"`
}

func prefixStrings(prefixes []netip.Prefix) []string {
	out := make([]string, 0, len(prefixes))
	for _, prefix := range prefixes {
		out = append(out, prefix.String())
	}
	return out
}

func addrStrings(addrs []netip.Addr) []string {
	out := make([]string, 0, len(addrs))
	for _, addr := range addrs {
		out = append(out, addr.String())
	}
	return out
}

func unixSecondsOrZero(t time.Time) int64 {
	if t.IsZero() {
		return 0
	}
	return t.Unix()
}

// Whole-segment match: keeps "tls-crypt-v2 client key authentication failed" out.
func errorIsAuthFailure(text string) bool {
	for _, joined := range strings.Split(text, " | ") {
		for _, segment := range strings.Split(joined, ": ") {
			if slices.Contains(authFailureTexts, strings.TrimLeft(segment, "(")) {
				return true
			}
		}
	}
	return false
}

func firstNonEmpty(values ...string) string {
	for _, value := range values {
		if value != "" {
			return value
		}
	}
	return ""
}

func challengeOf(tag string, protocol string, challenge *adapter.VPNAuthChallenge) *Challenge {
	out := &Challenge{
		EndpointTag: tag,
		ID:          challenge.ID,
		Username:    challenge.Username,
		Message:     challenge.Message,
		Banner:      challenge.Banner,
		Error:       challenge.Error,
		Deadline:    unixSecondsOrZero(challenge.Deadline),
	}
	switch {
	case challenge.Browser != nil:
		out.Kind = KindBrowser
		out.URL = challenge.Browser.URL
		if out.URL == "" && challenge.Browser.Cookies != nil {
			out.URL = challenge.Browser.Cookies.FinalURL
		}
	case protocol == C.VPNNetBird:
		out.Kind = KindLogin
		if challenge.Links != nil && len(challenge.Links.URLs) > 0 {
			link := challenge.Links.URLs[0]
			out.URL = link.URL
			out.UserCode = link.Code
			out.Deadline = unixSecondsOrZero(link.Deadline)
		}
	case challenge.Links != nil && len(challenge.Links.URLs) > 0:
		out.Kind = KindOpenURL
		out.URL = challenge.Links.URLs[0].URL
	case protocol == C.VPNOpenVPN && challenge.Form == nil:
		out.Kind = KindMessage
	case protocol == C.VPNOpenVPN:
		out.Kind = KindSecret
		for _, field := range challenge.Form.Fields {
			switch field.SubmissionKey {
			case C.VPNFieldUsername:
				out.Kind = KindCredentials
				out.Username = field.Value
			case C.VPNFieldSecret:
				out.Echo = field.Kind == C.VPNFieldKindText
				// Never both: a static challenge's prompt comes with credentials, a dynamic one's as the message.
				out.Message = firstNonEmpty(out.Message, field.Label)
			}
		}
	case challenge.Form != nil:
		out.Kind = KindForm
		out.Fields = make([]Field, 0, len(challenge.Form.Fields))
		for _, field := range challenge.Form.Fields {
			mapped := Field{
				SubmissionKey: field.SubmissionKey,
				Name:          field.Name,
				Label:         field.Label,
				Kind:          field.Kind,
				Value:         field.Value,
			}
			for _, choice := range field.Options {
				mapped.Options = append(mapped.Options, Choice{Value: choice.Value, Label: choice.Label})
			}
			out.Fields = append(out.Fields, mapped)
		}
	}
	return out
}

func statusOf(tag string, status adapter.VPNStatus) *Status {
	state := status.State()
	out := &Status{
		Tag:   tag,
		State: state,
		// While connecting, LastError carries the last failed attempt: IKEv2 and SSTP keep retrying.
		Error:      firstNonEmpty(status.Error, status.LastError),
		Connected:  state == adapter.VPNStateConnected,
		AuthFailed: state == StateError && errorIsAuthFailure(status.Error),
	}
	if info := status.TunnelInfo; info != nil {
		out.IPv4 = prefixStrings(info.IPv4)
		out.IPv6 = prefixStrings(info.IPv6)
		out.DNS = addrStrings(info.DNS)
		out.MTU = int32(info.MTU)
		out.ConnectedSince = unixSecondsOrZero(info.ConnectedSince)
		out.Server = info.Server
		out.Network = firstNonEmpty(info.Network, info.Transport)
		out.Cipher = info.Cipher
		out.Routes = prefixStrings(info.Routes)
		out.ExcludedRoutes = prefixStrings(info.ExcludedRoutes)
		out.SearchDomains = slices.Clone(info.SearchDomains)
	}
	if status.AuthChallenge != nil {
		out.Challenge = challengeOf(tag, status.ProtocolName, status.AuthChallenge)
	}
	return out
}

// source is what the endpoint types that report a state have in common.
type source interface {
	snapshot(tag string) *Status
	// Closes on the next status change, or once ctx is done.
	updated(ctx context.Context) <-chan struct{}
}

// sourceOf returns nil for an endpoint that reports no state.
func sourceOf(found adapter.Endpoint) source {
	switch endpoint := found.(type) {
	case adapter.VPNEndpoint:
		return vpnSource{endpoint}
	case adapter.TailscaleEndpoint:
		return tailscaleSource{endpoint}
	}
	return nil
}

type vpnSource struct {
	endpoint adapter.VPNEndpoint
}

func (s vpnSource) snapshot(tag string) *Status {
	return statusOf(tag, s.endpoint.VPNStatus())
}

func (s vpnSource) updated(context.Context) <-chan struct{} {
	return s.endpoint.StatusUpdated()
}

func notVPNEndpoint(tag string) error {
	return E.New("endpoint is not a VPN client: " + tag)
}

func noChallenges(tag string) error {
	return E.New("endpoint raises no sign-in challenges: " + tag)
}

// Lookup finds endpoint tag of the box whose service context is boxCtx.
func Lookup(boxCtx context.Context, tag string) (adapter.Endpoint, error) {
	outbounds := service.FromContext[adapter.OutboundManager](boxCtx)
	if outbounds == nil {
		return nil, E.New("nil outbound manager")
	}
	outbound, loaded := outbounds.Outbound(tag)
	if !loaded {
		return nil, E.New("endpoint not found: " + tag)
	}
	found, isEndpoint := outbound.(adapter.Endpoint)
	if !isEndpoint {
		return nil, E.New("not an endpoint: " + tag)
	}
	return found, nil
}

// Endpoint is a VPN endpoint seen through its status.
type Endpoint struct {
	tag    string
	source source
}

// Updated closes on the endpoint's next status change, or once ctx is done.
func (e *Endpoint) Updated(ctx context.Context) <-chan struct{} {
	return e.source.updated(ctx)
}

func (e *Endpoint) Snapshot() *Status {
	return e.source.snapshot(e.tag)
}

func Resolve(boxCtx context.Context, tag string) (*Endpoint, error) {
	found, err := Lookup(boxCtx, tag)
	if err != nil {
		return nil, err
	}
	source := sourceOf(found)
	if source == nil {
		return nil, notVPNEndpoint(tag)
	}
	return &Endpoint{tag: tag, source: source}, nil
}

// A challenge parks the endpoint on a human, so it is as terminal for the wait as connected/error.
func settled(status *Status) bool {
	return status.Connected || status.State == StateError || status.Challenge != nil
}

// Await waits up to timeout for the endpoint to connect, fail or raise a challenge; 0 answers at once.
func Await(ctx context.Context, endpoint *Endpoint, timeout time.Duration) *Status {
	if timeout <= 0 {
		return endpoint.Snapshot()
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	deadline := time.NewTimer(timeout)
	defer deadline.Stop()
	for {
		// Subscribed before the snapshot, so a change in between still wakes us.
		updated := endpoint.Updated(ctx)
		status := endpoint.Snapshot()
		if settled(status) {
			return status
		}
		select {
		case <-updated:
		case <-deadline.C:
			return status
		case <-ctx.Done():
			return status
		}
	}
}

// Tags lists the box's VPN endpoints, sorted.
func Tags(boxCtx context.Context) []string {
	outbounds := service.FromContext[adapter.OutboundManager](boxCtx)
	if outbounds == nil {
		return nil
	}
	var tags []string
	for _, outbound := range outbounds.Outbounds() {
		if found, isEndpoint := outbound.(adapter.Endpoint); isEndpoint && sourceOf(found) != nil {
			tags = append(tags, found.Tag())
		}
	}
	slices.Sort(tags)
	return tags
}

// Collect reads every tag at once, each waiting up to timeout as Await does; a tag that cannot be read says why in
// its Error.
func Collect(ctx context.Context, boxCtx context.Context, tags []string, timeout time.Duration) []*Status {
	out := make([]*Status, len(tags))
	var wg sync.WaitGroup
	for idx, tag := range tags {
		endpoint, err := Resolve(boxCtx, tag)
		if err != nil {
			out[idx] = &Status{Tag: tag, Error: err.Error()}
			continue
		}
		wg.Add(1)
		go func() {
			defer wg.Done()
			out[idx] = Await(ctx, endpoint, timeout)
		}()
	}
	wg.Wait()
	return out
}

func challengeError(action string, tag string, id string, err error) error {
	if err == nil {
		return nil
	}
	return E.Cause(err, action, " challenge ", id, " on ", tag)
}

// Submit answers challenge id on endpoint tag.
func Submit(boxCtx context.Context, tag string, id string, answer Answer) error {
	found, err := Lookup(boxCtx, tag)
	if err != nil {
		return err
	}
	if sourceOf(found) == nil {
		return notVPNEndpoint(tag)
	}
	if requester, requests := found.(adapter.VPNDeviceCodeRequester); requests {
		ctx, cancel := context.WithTimeout(boxCtx, C.TCPTimeout)
		defer cancel()
		return challengeError("submit", tag, id, requester.RequestDeviceCode(ctx, id))
	}
	endpoint, answers := found.(adapter.VPNAuthResponder)
	if !answers {
		return noChallenges(tag)
	}
	challenge := endpoint.VPNStatus().AuthChallenge
	// A browser challenge only accepts a BrowserResult; a form response would answer it with nothing.
	if challenge != nil && challenge.ID == id && challenge.Browser != nil {
		return E.New("browser (SSO) authentication is not supported")
	}
	values := make(map[string]string, len(answer.FormValues)+3)
	for key, value := range answer.FormValues {
		values[key] = value
	}
	for key, value := range map[string]string{C.VPNFieldUsername: answer.Username, C.VPNFieldPassword: answer.Password, C.VPNFieldSecret: answer.Secret} {
		if value != "" {
			values[key] = value
		}
	}
	err = endpoint.CompleteAuthChallenge(id, adapter.VPNAuthResponse{Form: &adapter.VPNAuthFormResponse{Values: values}})
	return challengeError("submit", tag, id, err)
}

type challengeCanceler interface {
	CancelAuthChallenge(challengeID string) error
}

// Cancel gives up challenge id on endpoint tag.
func Cancel(boxCtx context.Context, tag string, id string) error {
	found, err := Lookup(boxCtx, tag)
	if err != nil {
		return err
	}
	if sourceOf(found) == nil {
		return notVPNEndpoint(tag)
	}
	endpoint, answers := found.(challengeCanceler)
	if !answers {
		return noChallenges(tag)
	}
	return challengeError("cancel", tag, id, endpoint.CancelAuthChallenge(id))
}
