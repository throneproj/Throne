// Package defguard implements the Defguard Edge HTTP control plane.
// It never starts a WireGuard interface, forwards traffic, or stores credentials.
// The GUI owns enrollment and MFA interaction; the regular sing-box WireGuard
// endpoint receives the authorized session PSK only for the active configuration.
package defguard

import (
	"bytes"
	"context"
	"crypto/ecdh"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"runtime"
	"strings"
	"time"
)

const maxResponse = 4 << 20

type Request struct {
	Operation string          `json:"operation"`
	ProxyURL  string          `json:"proxy_url"`
	Cookie    string          `json:"cookie,omitempty"`
	Body      json.RawMessage `json:"body,omitempty"`
}
type Response struct {
	Body   json.RawMessage `json:"body,omitempty"`
	Cookie string          `json:"cookie,omitempty"`
	Status int             `json:"status,omitempty"`
	Error  string          `json:"error,omitempty"`
	Reason string          `json:"reason,omitempty"`
}
type operation struct {
	path       string
	enrollment bool
	psk        bool
}

var operations = map[string]operation{
	"enrollment_start":               {path: "api/v1/enrollment/start", enrollment: true},
	"enrollment_create_device":       {path: "api/v1/enrollment/create_device", enrollment: true},
	"enrollment_activate_user":       {path: "api/v1/enrollment/activate_user", enrollment: true},
	"enrollment_register_mfa_start":  {path: "api/v1/enrollment/register-mfa/code/start", enrollment: true},
	"enrollment_register_mfa_finish": {path: "api/v1/enrollment/register-mfa/code/finish", enrollment: true},
	"enrollment_network_info":        {path: "api/v1/enrollment/network_info", enrollment: true},
	"poll":                           {path: "api/v1/poll"},
	"mfa_start":                      {path: "api/v1/client-mfa/start"},
	"mfa_finish":                     {path: "api/v1/client-mfa/finish", psk: true},
	"mfa_flow_start":                 {path: "api/v1/mfa-flow/start"},
	"mfa_step_start":                 {path: "api/v1/mfa-flow/step-start"},
	"mfa_step_finish":                {path: "api/v1/mfa-flow/step-finish"},
}

// NewClient deliberately disallows redirects: enrollment tokens, cookies,
// user MFA codes and control-plane response cookies must stay at the selected
// HTTPS proxy, even when a server responds with a redirect.
func NewClient() *http.Client {
	return &http.Client{Timeout: 30 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
}

func baseURL(raw string) (*url.URL, error) {
	u, err := url.Parse(raw)
	if err != nil || u.Scheme != "https" || u.Hostname() == "" || u.User != nil || u.RawQuery != "" || u.ForceQuery || strings.Contains(raw, "#") {
		return nil, errors.New("Defguard requires an HTTPS proxy URL without credentials, query or fragment")
	}
	u.Path = strings.TrimRight(u.Path, "/") + "/"
	return u, nil
}

// This is the real platform information, encoded as protobuf string fields
// ClientPlatformInfo (fields 1,2,6,7). No device posture claims are fabricated.
func platformHeader() string {
	family := "unix"
	if runtime.GOOS == "windows" {
		family = "windows"
	}
	bitness := "64-bit"
	if runtime.GOARCH == "386" || runtime.GOARCH == "arm" {
		bitness = "32-bit"
	}
	b := []byte{}
	for _, f := range []struct {
		number byte
		value  string
	}{{1, family}, {2, runtime.GOOS}, {6, bitness}, {7, runtime.GOARCH}} {
		b = append(b, f.number<<3|2, byte(len(f.value)))
		b = append(b, f.value...)
	}
	return base64.StdEncoding.EncodeToString(b)
}

// Edge's error field is free text and can contain user input. Forward only
// known reasons, never the response text, to the enrollment dialog.
func enrollmentReason(body io.Reader) string {
	var reply struct {
		Error string `json:"error"`
	}
	const limit = 8 << 10
	data, err := io.ReadAll(io.LimitReader(body, limit+1))
	if err != nil || len(data) > limit || json.Unmarshal(data, &reply) != nil {
		return ""
	}
	switch strings.ToLower(strings.TrimSpace(reply.Error)) {
	case "password not strong enough":
		return "weak_password"
	case "password required for this user":
		return "password_required"
	case "user already enrolled", "user is already enrolled", "already active", "user already activated":
		return "already_enrolled"
	case "user is disabled", "can't add device to disabled user":
		return "disabled"
	case "invalid token", "token expired", "session expired":
		return "invalid_session"
	case "code invalid", "email code invalid":
		return "invalid_code"
	case "method not supported":
		return "unsupported_method"
	case "device not found":
		return "device_not_found"
	case "device already exists", "device name already exists", "device with this name already exists":
		return "name_taken"
	}
	return ""
}

func Run(ctx context.Context, client *http.Client, req Request) Response {
	if req.Operation == "keygen" {
		var raw [32]byte
		_, err := rand.Read(raw[:])
		if err != nil {
			return Response{Error: "WireGuard key generation failed"}
		}
		raw[0] &= 248
		raw[31] &= 127
		raw[31] |= 64
		key, err := ecdh.X25519().NewPrivateKey(raw[:])
		if err != nil {
			return Response{Error: "WireGuard key generation failed"}
		}
		b, _ := json.Marshal(map[string]string{"private_key": base64.StdEncoding.EncodeToString(key.Bytes()), "public_key": base64.StdEncoding.EncodeToString(key.PublicKey().Bytes())})
		return Response{Body: b}
	}
	op, ok := operations[req.Operation]
	if !ok {
		return Response{Error: "Unknown Defguard operation"}
	}
	base, err := baseURL(req.ProxyURL)
	if err != nil {
		return Response{Error: err.Error()}
	}
	var body map[string]json.RawMessage
	if err = json.Unmarshal(req.Body, &body); err != nil || body == nil {
		return Response{Error: "Expected a JSON object"}
	}
	endpoint := base.ResolveReference(&url.URL{Path: op.path})
	r, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint.String(), bytes.NewReader(req.Body))
	if err != nil {
		return Response{Error: "Cannot construct Defguard request"}
	}
	r.Header.Set("Content-Type", "application/json")
	r.Header.Set("User-Agent", "Throne Defguard integration (experimental)")
	// Header names and wire format follow the public Edge protocol. Do not
	// claim official-client or posture capabilities that are not implemented.
	r.Header.Set("defguard-client-platform", platformHeader())
	// Edge uses this semantic version to select the MFA wire protocol.
	// The user-agent identifies Throne; unsupported factors and policies fail closed.
	r.Header.Set("defguard-client-version", "2.2.0")
	if op.enrollment && req.Operation != "enrollment_start" {
		cookies, err := http.ParseCookie(req.Cookie)
		if err != nil || len(cookies) != 1 || cookies[0].Name != "defguard_proxy" || cookies[0].Value == "" {
			return Response{Error: "Missing enrollment session"}
		}
		r.AddCookie(cookies[0])
	}
	res, err := client.Do(r)
	if err != nil {
		return Response{Error: "Defguard request failed (network/TLS or timeout)"}
	}
	defer res.Body.Close()
	out := Response{Status: res.StatusCode}
	if res.StatusCode < 200 || res.StatusCode >= 300 {
		out.Error = fmt.Sprintf("Defguard rejected request (HTTP %d)", res.StatusCode)
		if op.enrollment && res.StatusCode >= 400 && res.StatusCode < 500 {
			out.Reason = enrollmentReason(res.Body)
		}
		return out
	}
	if req.Operation == "enrollment_start" {
		for _, cookie := range res.Cookies() {
			if cookie.Name == "defguard_proxy" && cookie.Value != "" {
				out.Cookie = cookie.Name + "=" + cookie.Value
				break
			}
		}
		if out.Cookie == "" {
			return Response{Status: res.StatusCode, Error: "Defguard did not return an enrollment session"}
		}
	}
	data, err := io.ReadAll(io.LimitReader(res.Body, maxResponse+1))
	if err != nil || len(data) > maxResponse {
		return Response{Status: res.StatusCode, Error: "Invalid or oversized Defguard response"}
	}
	if len(bytes.TrimSpace(data)) == 0 {
		data = []byte("{}")
	}
	if !json.Valid(data) {
		return Response{Status: res.StatusCode, Error: "Defguard returned invalid JSON"}
	}
	if op.psk {
		var key struct {
			PSK string `json:"preshared_key"`
		}
		if json.Unmarshal(data, &key) != nil || !ValidKey(key.PSK) {
			return Response{Status: res.StatusCode, Error: "Defguard did not provide a valid session PSK"}
		}
	}
	out.Body = data
	return out
}

func ValidKey(s string) bool {
	b, err := base64.StdEncoding.Strict().DecodeString(s)
	if err != nil || len(b) != 32 || base64.StdEncoding.EncodeToString(b) != s {
		return false
	}
	for _, v := range b {
		if v != 0 {
			return true
		}
	}
	return false
}

// ServeOne uses stdin/stdout instead of command-line arguments so tokens and
// keys do not appear in the process argument list.
func ServeOne(ctx context.Context, in io.Reader, out io.Writer) error {
	return json.NewEncoder(out).Encode(serveOne(ctx, in))
}

func serveOne(ctx context.Context, in io.Reader) Response {
	data, err := io.ReadAll(io.LimitReader(in, maxResponse+1))
	if err != nil || len(data) > maxResponse || !json.Valid(data) {
		return Response{Error: "Invalid Defguard request"}
	}
	// The two wire formats are disjoint. A partial relay envelope, even with
	// an extra top-level operation, must never fall back to a direct request.
	decode := func(v any) error {
		dec := json.NewDecoder(bytes.NewReader(data))
		dec.DisallowUnknownFields()
		return dec.Decode(v)
	}
	var req Request
	if decode(&req) == nil {
		return Run(ctx, NewClient(), req)
	}
	var guarded struct {
		Request Request `json:"guarded_request"`
		Port    int     `json:"relay_port"`
		Token   string  `json:"relay_token"`
	}
	if decode(&guarded) != nil {
		return Response{Error: "Invalid Defguard request"}
	}
	if _, err := EdgeAddress(guarded.Request.Operation, guarded.Request.ProxyURL); err != nil {
		return Response{Error: err.Error()}
	}
	client, err := NewGuardedClient(guarded.Port, guarded.Token)
	if err != nil {
		return Response{Error: err.Error()}
	}
	return Run(ctx, client, guarded.Request)
}
