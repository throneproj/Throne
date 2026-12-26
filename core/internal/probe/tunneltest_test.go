package probe

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"net"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/sagernet/sing-box/adapter"
	M "github.com/sagernet/sing/common/metadata"

	mDNS "github.com/miekg/dns"
)

// All endpoints are in memory. A probe cannot pass by reaching a system or public resolver.
type testTunnel struct {
	adapter.Outbound
	serve func(string, M.Socksaddr, net.Conn)
}

func (t testTunnel) Tag() string { return "route-1" }

func (t testTunnel) DialContext(_ context.Context, network string, server M.Socksaddr) (net.Conn, error) {
	client, peer := net.Pipe()
	go func() {
		defer peer.Close()
		t.serve(network, server, peer)
	}()
	return client, nil
}

func replyDNS(t *testing.T, conn net.Conn, edit func(*mDNS.Msg)) {
	t.Helper()
	var packet [4096]byte
	n, err := conn.Read(packet[:])
	if err != nil {
		return // Another server won or the caller cancelled.
	}
	var request mDNS.Msg
	if err = request.Unpack(packet[:n]); err != nil || len(request.Question) != 1 {
		t.Errorf("invalid DNS query: %v", err)
		return
	}
	reply := new(mDNS.Msg).SetReply(&request)
	edit(reply)
	wire, err := reply.Pack()
	if err != nil {
		t.Errorf("pack reply: %v", err)
		return
	}
	_, _ = conn.Write(wire)
}

func TestTunnelDNSLatency(t *testing.T) {
	for _, tc := range []struct {
		name      string
		edit      func(*mDNS.Msg)
		wantError bool
	}{
		{"answer", func(*mDNS.Msg) {}, false},
		{"refusal still measures RTT", func(m *mDNS.Msg) { m.Rcode = mDNS.RcodeRefused }, false},
		{"wrong ID", func(m *mDNS.Msg) { m.Id++ }, true},
		{"echo", func(m *mDNS.Msg) { m.Response = false }, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			out := testTunnel{serve: func(network string, dest M.Socksaddr, conn net.Conn) {
				if network != "udp" || dest.String() != "[2001:db8::1]:53" {
					t.Errorf("unexpected %s %s", network, dest)
				}
				replyDNS(t, conn, func(m *mDNS.Msg) {
					if q := m.Question[0]; q.Name != "." || q.Qtype != mDNS.TypeNS || m.RecursionDesired {
						t.Errorf("unexpected query: %+v", q)
					}
					tc.edit(m)
				})
			}}
			res := TunnelDNSLatency(t.Context(), out, []string{"2001:db8::1"}, time.Second)
			if (res.Error != nil) != tc.wantError || res.Tag != out.Tag() || (!tc.wantError && res.Duration < time.Millisecond) {
				t.Fatalf("result: %+v", res)
			}
		})
	}
}

func TestTunnelDNSStopsLosingDials(t *testing.T) {
	started, closed := make(chan struct{}), make(chan struct{})
	out := testTunnel{serve: func(network string, dest M.Socksaddr, conn net.Conn) {
		switch dest.String() {
		case "192.0.2.1:53":
			close(started)
			defer close(closed)
			_ = conn.SetReadDeadline(time.Now().Add(time.Second * 3))
			var buf [512]byte
			for {
				if _, err := conn.Read(buf[:]); err != nil {
					return
				}
			}
		case "192.0.2.2:53":
			<-started
			replyDNS(t, conn, func(*mDNS.Msg) {})
		default:
			t.Errorf("unexpected resolver %s", dest)
		}
	}}
	res := TunnelDNSLatency(t.Context(), out, []string{"192.0.2.1", "192.0.2.2"}, time.Second)
	if res.Error != nil {
		t.Fatal(res.Error)
	}
	select {
	case <-closed:
	case <-time.After(time.Second):
		t.Fatal("slower DNS socket left open")
	}
}

func TestTunnelDNSLimits(t *testing.T) {
	for _, input := range [][]string{nil, {"bad.invalid"}, {"192.0.2.1:53"}, {"0.0.0.0"}} {
		if res := TunnelDNSLatency(t.Context(), testTunnel{}, input, time.Second); res.Error == nil {
			t.Errorf("accepted %v", input)
		}
	}
	out := testTunnel{serve: func(_ string, _ M.Socksaddr, c net.Conn) {
		_, _ = c.Read(make([]byte, 256))
		_, _ = c.Read(make([]byte, 1))
	}}
	ctx, cancel := context.WithCancel(t.Context())
	cancel()
	if res := TunnelDNSLatency(ctx, out, []string{"192.0.2.1"}, time.Second); !errors.Is(res.Error, ErrTestAborted) {
		t.Errorf("cancelled: %+v", res)
	}
	if res := TunnelDNSLatency(t.Context(), out, []string{"192.0.2.1"}, 25*time.Millisecond); !errors.Is(res.Error, context.DeadlineExceeded) {
		t.Errorf("timeout: %+v", res)
	}
}

func TestTunnelDownloadPrivateResolver(t *testing.T) {
	out := testTunnel{serve: func(network string, dest M.Socksaddr, conn net.Conn) {
		switch network + " " + dest.String() {
		case "udp 192.0.2.1:53":
			replyDNS(t, conn, func(m *mDNS.Msg) {
				q := m.Question[0]
				if q.Name != "files.test." || q.Qtype != mDNS.TypeA {
					t.Errorf("unexpected query: %+v", q)
				}
				m.Answer = []mDNS.RR{&mDNS.A{Hdr: mDNS.RR_Header{Name: q.Name, Rrtype: mDNS.TypeA, Class: mDNS.ClassINET}, A: net.ParseIP("192.0.2.2")}}
			})
		case "tcp 192.0.2.2:80":
			req, err := http.ReadRequest(bufio.NewReader(conn))
			if err != nil || req.Host != "files.test" || req.Method != "GET" || req.Header.Get("Accept-Encoding") != "identity" {
				t.Errorf("request: %v %v", req, err)
				return
			}
			time.Sleep(10 * time.Millisecond)
			_, _ = fmt.Fprint(conn, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ndata")
		default:
			t.Errorf("unexpected dial %s %s", network, dest)
		}
	}}
	res := TunnelDownload(t.Context(), out, []string{"192.0.2.1"}, SpeedTestOptions{SimpleAddress: "http://files.test/file", Timeout: time.Second})
	if res.Error != nil || res.Tag != out.Tag() || res.DlBytes != 4 || res.DlSpeed == "" || res.UlSpeed != "" || !strings.HasSuffix(res.DlSpeed, "Kbps") {
		t.Fatalf("short file: %+v", res)
	}
}

func TestTunnelDownloadRejectsInvalidFiles(t *testing.T) {
	for _, tc := range []struct{ name, status, headers, body string }{
		{"HTTP error", "404 Not Found", "", "not found"},
		{"redirect", "302 Found", "Location: http://unwanted.test\r\n", "go"},
		{"login", "200 OK", "Content-Type: text/html; charset=utf-8\r\n", "login"},
		{"masked HTML", "200 OK", "Content-Type: application/octet-stream\r\n", "<!doctype html><html>login"},
		{"empty", "200 OK", "", ""},
		{"incomplete", "200 OK", "Content-Length: 90\r\n", "too short"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			out := testTunnel{serve: func(network string, dest M.Socksaddr, c net.Conn) {
				if network != "tcp" || dest.String() != "[2001:db8::2]:80" {
					t.Errorf("unexpected %s %s", network, dest)
				}
				if _, err := http.ReadRequest(bufio.NewReader(c)); err != nil {
					t.Error(err)
					return
				}
				_, _ = fmt.Fprintf(c, "HTTP/1.1 %s\r\n%sConnection: close\r\n\r\n%s", tc.status, tc.headers, tc.body)
			}}
			res := TunnelDownload(t.Context(), out, nil, SpeedTestOptions{SimpleAddress: "http://[2001:db8::2]/?secret", Timeout: time.Second})
			if res.Error == nil || res.DlSpeed != "" || strings.Contains(res.Error.Error(), "secret") {
				t.Fatalf("result: %+v", res)
			}
		})
	}
	out := testTunnel{serve: func(_ string, _ M.Socksaddr, _ net.Conn) { t.Error("unexpected external dial") }}
	res := TunnelDownload(t.Context(), out, nil, SpeedTestOptions{SimpleAddress: "http://noserver.test/?secret", Timeout: time.Second})
	if res.Error == nil || strings.Contains(res.Error.Error(), "secret") {
		t.Fatalf("missing resolver: %+v", res)
	}
}

func TestTunnelDownloadDeadline(t *testing.T) {
	for _, sendData := range []bool{true, false} {
		out := testTunnel{serve: func(_ string, _ M.Socksaddr, c net.Conn) {
			if _, err := http.ReadRequest(bufio.NewReader(c)); err != nil {
				return
			}
			if sendData {
				_, _ = fmt.Fprint(c, "HTTP/1.1 200 OK\r\nContent-Length: 8192\r\n\r\n"+strings.Repeat("x", 4096))
			}
			_, _ = c.Read(make([]byte, 1))
		}}
		start := time.Now()
		res := TunnelDownload(t.Context(), out, nil, SpeedTestOptions{SimpleAddress: "http://192.0.2.2/?secret", Timeout: 75 * time.Millisecond})
		if time.Since(start) > 2*time.Second {
			t.Fatal("deadline ignored")
		}
		if sendData {
			if res.Error != nil || res.DlBytes != 4096 || res.DlSpeed == "" {
				t.Fatalf("partial transfer lost: %+v", res)
			}
		} else if !errors.Is(res.Error, context.DeadlineExceeded) || res.DlSpeed != "" {
			t.Fatalf("no response: %+v", res)
		}
	}
}
