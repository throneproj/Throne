package defguard

import (
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"net/netip"
	"strconv"
	"strings"
	"sync/atomic"
	"time"

	"golang.org/x/net/idna"
)

// EdgeAddress validates the operation and returns the only TCP destination
// needed by the helper. Local operations such as keygen never need a relay.
func EdgeAddress(operation, proxyURL string) (string, error) {
	if _, ok := operations[operation]; !ok {
		return "", errors.New("Unknown Defguard operation")
	}
	u, err := baseURL(proxyURL)
	if err != nil {
		return "", err
	}
	port := "443"
	if value := u.Port(); value != "" || strings.HasSuffix(u.Host, ":") {
		n, err := strconv.ParseUint(value, 10, 16)
		if err != nil || n == 0 {
			return "", errors.New("Invalid Defguard port")
		}
		port = strconv.Itoa(int(n))
	}
	host := u.Hostname()
	if strings.HasPrefix(u.Host, "[") {
		ip, err := netip.ParseAddr(host)
		if err != nil || !ip.Is6() || ip.Zone() != "" {
			return "", errors.New("Invalid Defguard IPv6 address")
		}
	} else {
		host, err = idna.Lookup.ToASCII(host)
		if err != nil || host == "" || strings.HasPrefix(host, ".") || strings.Contains(host, "..") {
			return "", errors.New("Invalid Defguard host")
		}
	}
	return net.JoinHostPort(host, port), nil
}

// NewGuardedClient keeps TLS and HTTP inside the unprivileged helper. The
// core already has the destination over IPC. Only the one-time token goes
// before the TLS handshake, and only to the IPv4 loopback listener.
func NewGuardedClient(port int, token string) (*http.Client, error) {
	if port < 1 || port > 65535 || len(token) != 64 || strings.Trim(token, "0123456789abcdef") != "" {
		return nil, errors.New("Invalid Defguard relay")
	}
	address := net.JoinHostPort("127.0.0.1", strconv.Itoa(port))
	var used atomic.Bool
	client := NewClient()
	client.Transport = &http.Transport{
		Proxy:             nil,
		DisableKeepAlives: true,
		// A custom DialContext otherwise disables the default client's HTTP/2 negotiation.
		ForceAttemptHTTP2: true,
		DialContext: func(ctx context.Context, network, _ string) (net.Conn, error) {
			if network != "tcp" || used.Swap(true) {
				return nil, errors.New("Defguard relay unavailable")
			}
			dialer := net.Dialer{Timeout: 5 * time.Second}
			conn, err := dialer.DialContext(ctx, "tcp4", address)
			if err != nil {
				return nil, err
			}
			if _, err := io.WriteString(conn, token); err != nil {
				conn.Close()
				return nil, err
			}
			return conn, nil
		},
	}
	return client, nil
}
