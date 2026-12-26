package defguard

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func TestEdgeAddress(t *testing.T) {
	for input, want := range map[string]string{
		"https://Edge.Example.org/path": "edge.example.org:443",
		"https://127.0.0.1:1":           "127.0.0.1:1",
		"https://[2001:db8::1]:65535":   "[2001:db8::1]:65535",
		"https://bücher.example":        "xn--bcher-kva.example:443",
	} {
		for op := range operations {
			if got, err := EdgeAddress(op, input); err != nil || got != want {
				t.Errorf("%s %s: got %q, %v, want %q", op, input, got, err, want)
			}
		}
	}
	for _, input := range []string{
		"http://example.org", "https://", "https://secret@example.org", "https://example.org?secret",
		"https://example.org#secret", "https://[fe80::1%25eth0]", "https://[secret]",
		"https://2001:db8::1", "https://example.org:", "https://example.org:0", "https://example.org:65536",
		"https://example.org:secret", "https://secret..example",
	} {
		if got, err := EdgeAddress("poll", input); got != "" || err == nil || strings.Contains(err.Error(), "secret") {
			t.Errorf("invalid address %q returned %q, %v", input, got, err)
		}
	}
	for _, op := range []string{"", "keygen", "secret"} {
		if _, err := EdgeAddress(op, "https://example.org"); err == nil || strings.Contains(err.Error(), "secret") {
			t.Fatal("allowed a non-Edge operation or disclosed the operation in an error")
		}
	}
}

const relayToken = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

func TestGuardedClientRejectsInvalidRelay(t *testing.T) {
	for _, port := range []int{-1, 0, 65536} {
		if _, err := NewGuardedClient(port, relayToken); err == nil {
			t.Errorf("accepted relay port %d", port)
		}
	}
	for _, token := range []string{"", relayToken[:63], relayToken + "0", strings.ToUpper(relayToken), "x" + relayToken[1:], relayToken[:63] + "\n"} {
		if _, err := NewGuardedClient(443, token); err == nil {
			t.Error("accepted malformed relay token")
		}
	}
}

// Consume the one-time prefix before httptest performs the TLS handshake.
type relayListener struct {
	net.Listener
	accepted atomic.Int32
}

func (l *relayListener) Accept() (net.Conn, error) {
	conn, err := l.Listener.Accept()
	if err != nil {
		return nil, err
	}
	conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	var buf [64]byte
	if _, err := io.ReadFull(conn, buf[:]); err != nil || string(buf[:]) != relayToken {
		conn.Close()
		return nil, errors.New("missing or invalid one-time prefix")
	}
	conn.SetReadDeadline(time.Time{})
	l.accepted.Add(1)
	return conn, nil
}

func TestGuardedClientTLS(t *testing.T) {
	server := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.TLS.ServerName != "edge.example.com" || r.Host != "edge.example.com:8443" ||
			r.Method != http.MethodPost || r.URL.Path != "/edge/api/v1/enrollment/network_info" ||
			r.Header.Get("Cookie") != "defguard_proxy=session" {
			t.Error("lost Edge hostname, path or cookie")
		}
		w.Header().Set("Location", "/forbidden")
		w.WriteHeader(http.StatusTemporaryRedirect)
	}))
	listener := &relayListener{Listener: server.Listener}
	server.Listener = listener
	server.StartTLS()
	defer server.Close()
	port := listener.Addr().(*net.TCPAddr).Port
	run := func(host string) Response {
		client, err := NewGuardedClient(port, relayToken)
		if err != nil {
			t.Fatal(err)
		}
		transport := client.Transport.(*http.Transport)
		if transport.Proxy != nil {
			t.Fatal("relay must never use a proxy from the environment")
		}
		transport.TLSClientConfig = server.Client().Transport.(*http.Transport).TLSClientConfig.Clone()
		req := Request{Operation: "enrollment_network_info", ProxyURL: "https://" + host + ":8443/edge",
			Cookie: "defguard_proxy=session", Body: json.RawMessage(`{}`)}
		first := Run(t.Context(), client, req)
		if again := Run(t.Context(), client, req); again.Error == "" || again.Status != 0 {
			t.Error("relay token was reused")
		}
		return first
	}
	if res := run("edge.example.com"); res.Status != http.StatusTemporaryRedirect || res.Error == "" {
		t.Fatalf("expected redirect rejection, got %+v", res)
	}
	if res := run("invalid.example.net"); res.Status != 0 || res.Error == "" {
		t.Fatal("invalid TLS hostname accepted")
	}
	if got := listener.accepted.Load(); got != 2 {
		t.Errorf("expected one connection per client, got %d connections", got)
	}
}

func TestGuardedClientHTTP2SingleUse(t *testing.T) {
	var calls atomic.Int32
	server := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		if r.ProtoMajor != 2 || r.TLS.NegotiatedProtocol != "h2" {
			t.Errorf("expected HTTP/2 via ALPN, got %s with %q", r.Proto, r.TLS.NegotiatedProtocol)
		}
		if r.TLS.ServerName != "edge.example.com" || r.URL.Path != "/api/v1/client-mfa/start" {
			t.Error("lost Edge hostname or MFA path")
		}
		io.WriteString(w, `{"token":"test"}`)
	}))
	listener := &relayListener{Listener: server.Listener}
	server.Listener = listener
	server.EnableHTTP2 = true
	server.StartTLS()
	defer server.Close()

	client, err := NewGuardedClient(listener.Addr().(*net.TCPAddr).Port, relayToken)
	if err != nil {
		t.Fatal(err)
	}
	defer client.CloseIdleConnections()
	client.Transport.(*http.Transport).TLSClientConfig = server.Client().Transport.(*http.Transport).TLSClientConfig.Clone()
	req := Request{Operation: "mfa_start", ProxyURL: "https://edge.example.com", Body: json.RawMessage(`{}`)}
	if res := Run(t.Context(), client, req); res.Error != "" || res.Status != http.StatusOK {
		t.Fatalf("guarded MFA start failed: %+v", res)
	}
	if res := Run(t.Context(), client, req); res.Error == "" || res.Status != 0 {
		t.Error("a second HTTP/2 stream reused the grant")
	}
	if listener.accepted.Load() != 1 || calls.Load() != 1 {
		t.Errorf("expected one connection and one request, got %d and %d", listener.accepted.Load(), calls.Load())
	}
}

func TestServeOneWireFormats(t *testing.T) {
	serve := func(input string) Response {
		var out bytes.Buffer
		if err := ServeOne(t.Context(), strings.NewReader(input), &out); err != nil {
			t.Fatal(err)
		}
		var res Response
		if err := json.Unmarshal(out.Bytes(), &res); err != nil {
			t.Fatal(err)
		}
		return res
	}
	if res := serve(`{"operation":"keygen"}`); res.Error != "" || len(res.Body) == 0 {
		t.Fatal("legacy helper request rejected")
	}
	for _, input := range []string{
		`{"operation":"keygen","guarded_request":null}`,
		`{"operation":"keygen","relay_port":null}`,
		`{"operation":"keygen","relay_token":"secret"}`,
		`{"operation":"keygen"}{"guarded_request":{}}`,
		`{"guarded_request":{"operation":"poll","proxy_url":"https://example.org","body":{}}}`,
		fmt.Sprintf(`{"guarded_request":{"operation":"keygen"},"relay_port":1234,"relay_token":"%s"}`, relayToken),
	} {
		res := serve(input)
		if res.Error == "" || res.Status != 0 || res.Body != nil || strings.Contains(res.Error, "secret") || strings.Contains(res.Error, relayToken) {
			t.Error("malformed envelope processed or leaked sensitive information")
		}
	}
	server := httptest.NewUnstartedServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {
		t.Error("untrusted TLS certificate accepted")
	}))
	listener := &relayListener{Listener: server.Listener}
	server.Listener = listener
	server.StartTLS()
	defer server.Close()
	input := fmt.Sprintf(`{"guarded_request":{"operation":"poll","proxy_url":"https://edge.example.com","body":{}},"relay_port":%d,"relay_token":"%s"}`,
		listener.Addr().(*net.TCPAddr).Port, relayToken)
	if res := serve(input); res.Error == "" || res.Status != 0 || listener.accepted.Load() != 1 {
		t.Fatal("expected a single guarded connection with failed certificate verification")
	}
}
