package outline_test

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"slices"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"ThroneCore/internal/boxmain"
	"ThroneCore/internal/outline"
	"github.com/coder/websocket"
	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/option"
	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"
	"golang.getoutline.org/sdk/transport/shadowsocks"
)

const (
	testMethod   = "chacha20-ietf-poly1305"
	testPassword = "outlineTestSecret01" // base64-clean, so the configurl ss:// key parses in every base64 dialect
	testPrefix   = "\u0016\u0003\u0001\x00\u00dc"

	maxTestDatagram = 65536
)

var testPrefixBytes = []byte{0x16, 0x03, 0x01, 0x00, 0xdc}

func newTestKey(t *testing.T) *shadowsocks.EncryptionKey {
	t.Helper()
	key, err := shadowsocks.NewEncryptionKey(testMethod, testPassword)
	if err != nil {
		t.Fatal(err)
	}
	return key
}

func splitServerPort(t *testing.T, addr string) (string, uint16) {
	t.Helper()
	host, portText, err := net.SplitHostPort(addr)
	if err != nil {
		t.Fatal(err)
	}
	port, err := strconv.ParseUint(portText, 10, 16)
	if err != nil {
		t.Fatal(err)
	}
	return host, uint16(port)
}

func newBasicOutbound(t *testing.T, remoteDialer N.Dialer, serverAddr string, networks []string, prefix string) (adapter.Outbound, error) {
	t.Helper()
	host, port := splitServerPort(t, serverAddr)
	var networkList option.NetworkList
	if len(networks) == 1 {
		networkList = option.NetworkList(networks[0])
	}
	return outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
		ServerOptions: option.ServerOptions{Server: host, ServerPort: port},
		Method:        testMethod,
		Password:      testPassword,
		Prefix:        prefix,
		Network:       networkList,
	}, remoteDialer)
}

func jsonQuote(text string) string {
	quoted, err := json.Marshal(text)
	if err != nil {
		// json.Marshal of a string cannot fail; keep the compiler honest.
		panic(err)
	}
	return string(quoted)
}

// directDialer is a minimal N.Dialer over the standard library, used as the
// inner dialer of the loopback tests.
type directDialer struct{}

func (directDialer) DialContext(ctx context.Context, network string, destination M.Socksaddr) (net.Conn, error) {
	return (&net.Dialer{}).DialContext(ctx, network, destination.String())
}

func (directDialer) ListenPacket(ctx context.Context, destination M.Socksaddr) (net.PacketConn, error) {
	return net.ListenPacket("udp", "127.0.0.1:0")
}

// recordingDialer records every N.Dialer call and delegates to inner.
type recordingDialer struct {
	inner N.Dialer

	mu    sync.Mutex
	calls []string
}

func (d *recordingDialer) DialContext(ctx context.Context, network string, destination M.Socksaddr) (net.Conn, error) {
	d.record(network + " " + destination.String())
	return d.inner.DialContext(ctx, network, destination)
}

func (d *recordingDialer) ListenPacket(ctx context.Context, destination M.Socksaddr) (net.PacketConn, error) {
	d.record("udp-listen " + destination.String())
	return d.inner.ListenPacket(ctx, destination)
}

func (d *recordingDialer) record(call string) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.calls = append(d.calls, call)
}

func (d *recordingDialer) snapshot() []string {
	d.mu.Lock()
	defer d.mu.Unlock()
	return append([]string(nil), d.calls...)
}

// failingDialer always fails, proving that a transport path really goes
// through the injected N.Dialer instead of a default net.Dialer.
type failingDialer struct{}

var errDialerFailure = errors.New("outline-test: N.Dialer failure sentinel")

func (failingDialer) DialContext(ctx context.Context, network string, destination M.Socksaddr) (net.Conn, error) {
	return nil, errDialerFailure
}

func (failingDialer) ListenPacket(ctx context.Context, destination M.Socksaddr) (net.PacketConn, error) {
	return nil, errDialerFailure
}

func errContains(err error, target error) bool {
	return err != nil && (errors.Is(err, target) || strings.Contains(err.Error(), target.Error()))
}

// rawTCPEcho accepts connections, records the first saltSize bytes of each
// stream and echoes everything back verbatim. The shadowsocks framing is
// symmetric, so echoing the client's own salt||ciphertext is a valid response.
type rawTCPEcho struct {
	listener net.Listener
	saltSize int

	mu    sync.Mutex
	salts [][]byte
}

func startRawTCPEcho(t *testing.T, saltSize int) *rawTCPEcho {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	server := &rawTCPEcho{listener: listener, saltSize: saltSize}
	go server.serve()
	t.Cleanup(func() { listener.Close() })
	return server
}

func (s *rawTCPEcho) addr() string {
	return s.listener.Addr().String()
}

func (s *rawTCPEcho) serve() {
	for {
		conn, err := s.listener.Accept()
		if err != nil {
			return
		}
		go func() {
			data, err := io.ReadAll(conn)
			if err != nil {
				conn.Close()
				return
			}
			if len(data) >= s.saltSize {
				s.mu.Lock()
				s.salts = append(s.salts, data[:s.saltSize])
				s.mu.Unlock()
			}
			conn.Write(data)
			conn.Close()
		}()
	}
}

func (s *rawTCPEcho) recordedSalts() [][]byte {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([][]byte(nil), s.salts...)
}

// rawUDPEcho is a real RFC1928 Shadowsocks UDP echo server: it unpacks each
// datagram with the test key, records the salt and the decoded target address,
// and answers with a freshly packed datagram whose SOCKS5 address header
// carries this server's own address as the source.
type rawUDPEcho struct {
	packetConn net.PacketConn
	key        *shadowsocks.EncryptionKey
	prefix     []byte

	mu     sync.Mutex
	first  []byte
	salt   []byte
	target net.Addr
}

func startRawUDPEcho(t *testing.T, key *shadowsocks.EncryptionKey, prefix string) *rawUDPEcho {
	t.Helper()
	packetConn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	decodedPrefix, err := outline.DecodeOutlinePrefixForTest(prefix)
	if err != nil {
		t.Fatal(err)
	}
	server := &rawUDPEcho{packetConn: packetConn, key: key, prefix: decodedPrefix}
	go server.serve()
	t.Cleanup(func() { packetConn.Close() })
	return server
}

func (s *rawUDPEcho) addr() string {
	return s.packetConn.LocalAddr().String()
}

func (s *rawUDPEcho) serve() {
	buf := make([]byte, maxTestDatagram)
	for {
		n, peer, err := s.packetConn.ReadFrom(buf)
		if err != nil {
			return
		}
		datagram := buf[:n]
		plaintext, err := shadowsocks.Unpack(nil, datagram, s.key)
		if err != nil {
			continue
		}
		target, payload, err := outline.DecodeSocksAddrForTest(plaintext)
		if err != nil {
			continue
		}
		s.mu.Lock()
		if s.first == nil {
			s.first = append([]byte(nil), datagram...)
			if len(datagram) >= s.key.SaltSize() {
				s.salt = append([]byte(nil), datagram[:s.key.SaltSize()]...)
			}
			s.target = target
		}
		s.mu.Unlock()

		head, err := outline.EncodeSocksAddrForTest(target)
		if err != nil {
			continue
		}
		framed := make([]byte, 0, len(head)+len(payload))
		framed = append(framed, head...)
		framed = append(framed, payload...)
		response := make([]byte, s.key.SaltSize()+s.key.TagSize()+len(framed))
		packed, err := shadowsocks.PackSalt(response, framed, s.key, shadowsocks.NewPrefixSaltGenerator(s.prefix))
		if err != nil {
			continue
		}
		s.packetConn.WriteTo(packed, peer)
	}
}

func (s *rawUDPEcho) recordedFirstPacket() []byte {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.first...)
}

func (s *rawUDPEcho) recordedSalt() []byte {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.salt...)
}

func (s *rawUDPEcho) recordedTarget() net.Addr {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.target
}

// resolveTestAddr turns a "host:port" test address into a net.Addr for
// net.PacketConn.WriteTo.
func resolveTestAddr(t *testing.T, addr string) net.Addr {
	t.Helper()
	resolved, err := net.ResolveUDPAddr("udp", addr)
	if err != nil {
		t.Fatal(err)
	}
	return resolved
}

// startWSEcho runs an HTTP server that echoes every websocket message; the
// returned URL is http://127.0.0.1:port.
func startWSEcho(t *testing.T) string {
	t.Helper()
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, err := websocket.Accept(w, r, nil)
		if err != nil {
			return
		}
		defer conn.CloseNow()
		ctx := r.Context()
		for {
			messageType, data, err := conn.Read(ctx)
			if err != nil {
				return
			}
			if err := conn.Write(ctx, messageType, data); err != nil {
				return
			}
		}
	}))
	t.Cleanup(server.Close)
	return server.URL
}

func readStreamWithDeadline(t *testing.T, conn net.Conn, timeout time.Duration) []byte {
	t.Helper()
	_ = conn.SetReadDeadline(time.Now().Add(timeout))
	var collected []byte
	buf := make([]byte, 4096)
	for {
		n, err := conn.Read(buf)
		if n > 0 {
			collected = append(collected, buf[:n]...)
		}
		if err != nil {
			return collected
		}
	}
}

func readPacketWithTimeout(t *testing.T, packetConn net.PacketConn, timeout time.Duration) []byte {
	t.Helper()
	type result struct {
		data []byte
		err  error
	}
	done := make(chan result, 1)
	go func() {
		buf := make([]byte, maxTestDatagram)
		n, _, err := packetConn.ReadFrom(buf)
		if err != nil {
			done <- result{nil, err}
			return
		}
		done <- result{append([]byte(nil), buf[:n]...), nil}
	}()
	select {
	case res := <-done:
		if res.err != nil {
			t.Fatal(res.err)
		}
		return res.data
	case <-time.After(timeout):
		t.Fatal("udp read timed out")
		return nil
	}
}

// TestCheckValidConfigs runs boxmain.Check over valid basic, advanced YAML
// and configurl pipeline configs.
func TestCheckValidConfigs(t *testing.T) {
	keyText := base64.StdEncoding.EncodeToString([]byte(testMethod + ":" + testPassword))
	advancedYAML := strings.Join([]string{
		"transport:",
		"  $type: tcpudp",
		"  tcp:",
		"    $type: shadowsocks",
		"    endpoint: 127.0.0.1:8388",
		"    cipher: chacha20-ietf-poly1305",
		"    secret: anchorSecret",
		"  udp:",
		"    $type: shadowsocks",
		"    endpoint:",
		"      $type: websocket",
		"      url: ws://127.0.0.1:8080/udp",
		"    cipher: chacha20-ietf-poly1305",
		"    secret: anchorSecret",
		"",
	}, "\n")
	pipeline := "ss://" + keyText + "@127.0.0.1:8388|split:2|tlsfrag:1"
	configs := []struct {
		name   string
		config string
	}{
		{"basic", `{"log":{"level":"warn"},"route":{"final":"basic"},"outbounds":[{"type":"outline","tag":"basic","server":"127.0.0.1","server_port":8388,"method":"chacha20-ietf-poly1305","password":"` + testPassword + `","network":["tcp","udp"]}]}`},
		{"advanced yaml", `{"log":{"level":"warn"},"route":{"final":"adv"},"outbounds":[{"type":"outline","tag":"adv","transport_config":` + jsonQuote(advancedYAML) + `}]}`},
		{"configurl pipeline", `{"log":{"level":"warn"},"route":{"final":"pipe"},"outbounds":[{"type":"outline","tag":"pipe","transport_config":` + jsonQuote(pipeline) + `}]}`},
	}
	for _, testCase := range configs {
		t.Run(testCase.name, func(t *testing.T) {
			if err := boxmain.Check([]byte(testCase.config)); err != nil {
				t.Fatal(err)
			}
		})
	}
}

// TestCheckInvalidConfigs runs boxmain.Check over configs that must fail.
func TestCheckInvalidConfigs(t *testing.T) {
	cases := []struct {
		name   string
		config string
	}{
		{"prefix rune above U+00FF", `{"outbounds":[{"type":"outline","tag":"o","server":"127.0.0.1","server_port":8388,"method":"chacha20-ietf-poly1305","password":"***","prefix":"\u0100"}]}`},
		{"prefix longer than salt", `{"outbounds":[{"type":"outline","tag":"o","server":"127.0.0.1","server_port":8388,"method":"chacha20-ietf-poly1305","password":"***","prefix":"` + strings.Repeat("a", 40) + `"}]}`},
		{"unknown cipher", `{"outbounds":[{"type":"outline","tag":"o","server":"127.0.0.1","server_port":8388,"method":"bogus-cipher","password":"***"}]}`},
		{"unknown $type", `{"outbounds":[{"type":"outline","tag":"o","transport_config":"$type: bogus"}]}`},
		{"missing server", `{"outbounds":[{"type":"outline","tag":"o","method":"chacha20-ietf-poly1305","password":"***"}]}`},
	}
	for _, testCase := range cases {
		t.Run(testCase.name, func(t *testing.T) {
			if err := boxmain.Check([]byte(testCase.config)); err == nil {
				t.Fatal("expected an error, got nil")
			}
		})
	}
}

// TestLoopbackBasic runs the basic mode over loopback: TCP with the binary
// prefix (raw first bytes on the socket + round trip) and a UDP round trip.
func TestLoopbackBasic(t *testing.T) {
	key := newTestKey(t)
	tcpServer := startRawTCPEcho(t, key.SaltSize())
	udpServer := startRawUDPEcho(t, key, testPrefix)
	payload := []byte("hello-outline")

	tcpOutbound, err := newBasicOutbound(t, directDialer{}, tcpServer.addr(), []string{"tcp"}, testPrefix)
	if err != nil {
		t.Fatal(err)
	}
	conn, err := tcpOutbound.DialContext(context.Background(), N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := conn.Write(payload); err != nil {
		t.Fatal(err)
	}
	halfCloser, ok := conn.(interface{ CloseWrite() error })
	if !ok {
		t.Fatal("stream conn has no CloseWrite")
	}
	if err := halfCloser.CloseWrite(); err != nil {
		t.Fatal(err)
	}
	echoed := readStreamWithDeadline(t, conn, 5*time.Second)
	if !bytes.HasSuffix(echoed, payload) {
		t.Fatalf("tcp round trip = %q, want suffix %q", echoed, payload)
	}
	if err := conn.Close(); err != nil {
		t.Fatal(err)
	}
	salts := tcpServer.recordedSalts()
	if len(salts) == 0 {
		t.Fatal("server recorded no salt")
	}
	if !bytes.HasPrefix(salts[0], testPrefixBytes) {
		t.Fatalf("salt = %x, want prefix %x", salts[0], testPrefixBytes)
	}

	udpOutbound, err := newBasicOutbound(t, directDialer{}, udpServer.addr(), []string{"udp"}, testPrefix)
	if err != nil {
		t.Fatal(err)
	}
	// The transport's own packet conn: WriteTo/ReadFrom carry true RFC1928
	// Shadowsocks addresses end to end.
	packetConn, err := udpOutbound.ListenPacket(context.Background(), M.ParseSocksaddr(udpServer.addr()))
	if err != nil {
		t.Fatal(err)
	}
	defer packetConn.Close()
	target := resolveTestAddr(t, udpServer.addr())
	if _, err := packetConn.WriteTo(payload, target); err != nil {
		t.Fatal(err)
	}
	echoBuf := make([]byte, maxTestDatagram)
	_ = packetConn.SetReadDeadline(time.Now().Add(5 * time.Second))
	echo, source, err := packetConn.ReadFrom(echoBuf)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(echoBuf[:echo], payload) {
		t.Fatalf("udp round trip = %q, want %q", echoBuf[:echo], payload)
	}
	if source == nil || source.String() != udpServer.addr() {
		t.Fatalf("udp source address = %v, want %s", source, udpServer.addr())
	}
	salt := udpServer.recordedSalt()
	if len(salt) == 0 {
		t.Fatal("server recorded no salt")
	}
	if !bytes.HasPrefix(salt, testPrefixBytes) {
		t.Fatalf("udp salt = %x, want prefix %x", salt, testPrefixBytes)
	}
	gotTarget := udpServer.recordedTarget()
	if gotTarget == nil || gotTarget.String() != udpServer.addr() {
		t.Fatalf("udp target address = %v, want %s", gotTarget, udpServer.addr())
	}
}

// TestLoopbackAdvancedYAML runs tcpudp + websocket (ws://127.0.0.1:<port>/tcp
// and /udp) + shadowsocks with YAML anchors &/*/<< over loopback.
func TestLoopbackAdvancedYAML(t *testing.T) {
	wsServer := startWSEcho(t)
	wsHostPort := strings.TrimPrefix(wsServer, "http://")
	config := fmt.Sprintf(`transport:
  $type: tcpudp
  tcp:
    $type: shadowsocks
    endpoint:
      $type: websocket
      url: ws://%s/tcp
    prefix: "\x16\x03\x01\x00\xdc"
    <<: &ssCreds
      cipher: chacha20-ietf-poly1305
      secret: %s
  udp:
    $type: shadowsocks
    endpoint:
      $type: websocket
      url: ws://%s/udp
    prefix: "\x16\x03\x01\x00\xdc"
    <<: *ssCreds
`, wsHostPort, testPassword, wsHostPort)

	h, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
		TransportConfig: config,
	}, directDialer{})
	if err != nil {
		t.Fatal(err)
	}
	payload := []byte("hello-outline")

	conn, err := h.DialContext(context.Background(), N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := conn.Write(payload); err != nil {
		t.Fatal(err)
	}
	halfCloser, ok := conn.(interface{ CloseWrite() error })
	if !ok {
		t.Fatal("stream conn has no CloseWrite")
	}
	if err := halfCloser.CloseWrite(); err != nil {
		t.Fatal(err)
	}
	echoed := readStreamWithDeadline(t, conn, 5*time.Second)
	if !bytes.HasSuffix(echoed, payload) {
		t.Fatalf("tcp round trip = %q, want suffix %q", echoed, payload)
	}
	if err := conn.Close(); err != nil {
		t.Fatal(err)
	}

	packetConn, err := h.ListenPacket(context.Background(), M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	defer packetConn.Close()
	if _, err := packetConn.WriteTo(payload, resolveTestAddr(t, "127.0.0.1:9")); err != nil {
		t.Fatal(err)
	}
	echo := readPacketWithTimeout(t, packetConn, 5*time.Second)
	if !bytes.Equal(echo, payload) {
		t.Fatalf("udp round trip = %q, want %q", echo, payload)
	}
}

// TestLoopbackConfigurlPipeline runs the configurl pipeline split:2|ss://...
// over loopback.
func TestLoopbackConfigurlPipeline(t *testing.T) {
	key := newTestKey(t)
	tcpServer := startRawTCPEcho(t, key.SaltSize())
	keyText := base64.StdEncoding.EncodeToString([]byte(testMethod + ":" + testPassword))
	pipeline := fmt.Sprintf("split:2|ss://%s@%s?prefix=%s", keyText, tcpServer.addr(), url.QueryEscape(testPrefix))

	h, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
		TransportConfig: pipeline,
	}, directDialer{})
	if err != nil {
		t.Fatal(err)
	}
	payload := []byte("hello-outline")
	conn, err := h.DialContext(context.Background(), N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := conn.Write(payload); err != nil {
		t.Fatal(err)
	}
	halfCloser, ok := conn.(interface{ CloseWrite() error })
	if !ok {
		t.Fatal("stream conn has no CloseWrite")
	}
	if err := halfCloser.CloseWrite(); err != nil {
		t.Fatal(err)
	}
	echoed := readStreamWithDeadline(t, conn, 5*time.Second)
	if !bytes.HasSuffix(echoed, payload) {
		t.Fatalf("round trip = %q, want suffix %q", echoed, payload)
	}
	if err := conn.Close(); err != nil {
		t.Fatal(err)
	}
	salts := tcpServer.recordedSalts()
	if len(salts) == 0 {
		t.Fatal("server recorded no salt")
	}
	if !bytes.HasPrefix(salts[0], testPrefixBytes) {
		t.Fatalf("salt = %x, want prefix %x", salts[0], testPrefixBytes)
	}
}

// TestOutboundDialerSecurity verifies that every socket the outbound opens
// goes through the injected N.Dialer: a recording dialer sees the TCP, UDP and
// websocket dials, and a failing dialer makes every path fail (a bypass via
// the default net.Dialer would succeed against the live loopback servers).
func TestOutboundDialerSecurity(t *testing.T) {
	key := newTestKey(t)
	tcpServer := startRawTCPEcho(t, key.SaltSize())
	udpServer := startRawUDPEcho(t, key, "")
	wsServer := startWSEcho(t)
	wsHostPort := strings.TrimPrefix(wsServer, "http://")
	wsConfig := fmt.Sprintf(`$type: shadowsocks
cipher: %s
secret: %s
endpoint:
  $type: websocket
  url: ws://%s/tcp
`, testMethod, testPassword, wsHostPort)
	ctx := context.Background()

	// Phase 1: the recording dialer sees every call.
	recorder := &recordingDialer{inner: directDialer{}}

	basicTCP, err := newBasicOutbound(t, recorder, tcpServer.addr(), []string{"tcp"}, testPrefix)
	if err != nil {
		t.Fatal(err)
	}
	conn, err := basicTCP.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := conn.Write([]byte("tcp-roundtrip")); err != nil {
		t.Fatal(err)
	}
	if closer, ok := conn.(interface{ CloseWrite() error }); ok {
		if err := closer.CloseWrite(); err != nil {
			t.Fatal(err)
		}
	} else {
		t.Fatal("stream conn has no CloseWrite")
	}
	if echoed := readStreamWithDeadline(t, conn, 5*time.Second); !bytes.HasSuffix(echoed, []byte("tcp-roundtrip")) {
		t.Fatalf("tcp round trip = %q", echoed)
	}
	if err := conn.Close(); err != nil {
		t.Fatal(err)
	}

	basicUDP, err := newBasicOutbound(t, recorder, udpServer.addr(), []string{"udp"}, testPrefix)
	if err != nil {
		t.Fatal(err)
	}
	packetConn, err := basicUDP.ListenPacket(ctx, M.ParseSocksaddr(udpServer.addr()))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := packetConn.WriteTo([]byte("udp-roundtrip"), resolveTestAddr(t, udpServer.addr())); err != nil {
		t.Fatal(err)
	}
	if echo := readPacketWithTimeout(t, packetConn, 5*time.Second); !bytes.Equal(echo, []byte("udp-roundtrip")) {
		t.Fatalf("udp round trip = %q", echo)
	}
	if err := packetConn.Close(); err != nil {
		t.Fatal(err)
	}

	wsOutbound, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
		TransportConfig: wsConfig,
	}, recorder)
	if err != nil {
		t.Fatal(err)
	}
	wsConn, err := wsOutbound.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := wsConn.Write([]byte("ws-roundtrip")); err != nil {
		t.Fatal(err)
	}
	if closer, ok := wsConn.(interface{ CloseWrite() error }); ok {
		if err := closer.CloseWrite(); err != nil {
			t.Fatal(err)
		}
	} else {
		t.Fatal("websocket stream conn has no CloseWrite")
	}
	if echoed := readStreamWithDeadline(t, wsConn, 5*time.Second); !bytes.HasSuffix(echoed, []byte("ws-roundtrip")) {
		t.Fatalf("websocket round trip = %q", echoed)
	}
	if err := wsConn.Close(); err != nil {
		t.Fatal(err)
	}

	calls := recorder.snapshot()
	for _, want := range []string{
		"tcp " + tcpServer.addr(),
		"udp " + udpServer.addr(),
		"tcp " + wsHostPort,
	} {
		if !slices.Contains(calls, want) {
			t.Fatalf("recording dialer missed %q; calls: %v", want, calls)
		}
	}

	// Phase 2: with a failing N.Dialer every path must fail with the
	// sentinel; a component that bypassed N.Dialer would connect to the
	// live loopback servers instead.
	failing := failingDialer{}
	bypassCases := []struct {
		name     string
		build    func() (adapter.Outbound, error)
		exercise func(out adapter.Outbound) error
	}{
		{
			name: "basic tcp",
			build: func() (adapter.Outbound, error) {
				return newBasicOutbound(t, failing, tcpServer.addr(), []string{"tcp"}, "")
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
				return err
			},
		},
		{
			name: "basic udp",
			build: func() (adapter.Outbound, error) {
				return newBasicOutbound(t, failing, udpServer.addr(), []string{"udp"}, "")
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.ListenPacket(ctx, M.ParseSocksaddr(udpServer.addr()))
				return err
			},
		},
		{
			name: "websocket stream",
			build: func() (adapter.Outbound, error) {
				return outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
					TransportConfig: wsConfig,
				}, failing)
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
				return err
			},
		},
		{
			name: "websocket packet",
			build: func() (adapter.Outbound, error) {
				return outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
					TransportConfig: wsConfig,
				}, failing)
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.ListenPacket(ctx, M.ParseSocksaddr("127.0.0.1:9"))
				return err
			},
		},
		{
			name: "configurl pipeline",
			build: func() (adapter.Outbound, error) {
				return outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
					TransportConfig: fmt.Sprintf("split:2|ss://%s@%s", base64.StdEncoding.EncodeToString([]byte(testMethod+":"+testPassword)), tcpServer.addr()),
				}, failing)
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
				return err
			},
		},
		{
			name: "shadowsocks yaml",
			build: func() (adapter.Outbound, error) {
				return outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
					TransportConfig: fmt.Sprintf("$type: shadowsocks\nendpoint: %s\ncipher: %s\nsecret: %s\n", tcpServer.addr(), testMethod, testPassword),
				}, failing)
			},
			exercise: func(out adapter.Outbound) error {
				_, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
				return err
			},
		},
	}
	for _, testCase := range bypassCases {
		t.Run(testCase.name, func(t *testing.T) {
			out, err := testCase.build()
			if err != nil {
				t.Fatal(err)
			}
			err = testCase.exercise(out)
			if err == nil {
				t.Fatal("path succeeded: N.Dialer was bypassed")
			}
			if !errContains(err, errDialerFailure) {
				t.Fatalf("error %v does not carry the dialer sentinel", err)
			}
		})
	}
}

// secretURLDialer fails every dial with an error that quotes the secret
// websocket URL, so the sanitization tests can prove the outbound never
// echoes it back to the caller.
type secretURLDialer struct{}

func (secretURLDialer) DialContext(ctx context.Context, network string, destination M.Socksaddr) (net.Conn, error) {
	return nil, fmt.Errorf("Get %q: boom", "https://example.com/secret-token?key=XYZ123")
}

func (secretURLDialer) ListenPacket(ctx context.Context, destination M.Socksaddr) (net.PacketConn, error) {
	return nil, fmt.Errorf("Get %q: boom", "https://example.com/secret-token?key=XYZ123")
}

// TestDecodeSocksAddrTruncatedFQDN verifies that a truncated SOCKS5 FQDN
// header is reported as an error instead of panicking, and that a complete
// header decodes cleanly into host:port plus payload.
func TestDecodeSocksAddrTruncatedFQDN(t *testing.T) {
	truncated := [][]byte{
		{0x03, 5, 'a', 'b', 'c', 'd', 'e', 0x00}, // 3+domainLen bytes: missing the second port byte
		{0x03, 5, 'a', 'b', 'c', 'd', 'e'},       // 2+domainLen bytes: missing both port bytes
	}
	for _, payload := range truncated {
		_, _, err := outline.DecodeSocksAddrForTest(payload)
		if err == nil {
			t.Fatalf("truncated payload %v returned no error", payload)
		}
	}

	domain := "abcde"
	full := []byte{0x03, byte(len(domain))}
	full = append(full, domain...)
	full = append(full, 0x1f, 0x90) // port 8080
	full = append(full, 'p', 'l')   // 4+domainLen+2 bytes total, with a trailing payload
	target, rest, err := outline.DecodeSocksAddrForTest(full)
	if err != nil {
		t.Fatal(err)
	}
	got := target.String()
	if !strings.Contains(got, "abcde") || !strings.Contains(got, "8080") {
		t.Fatalf("decoded target = %q, want host abcde port 8080", got)
	}
	if string(rest) != "pl" {
		t.Fatalf("decoded payload = %q, want %q", rest, "pl")
	}
}

// TestErrorSanitizationNoSecrets verifies that errors surfaced to the caller
// never leak the configured secret, the websocket URL token or the base64
// ss:// key fragment.
func TestErrorSanitizationNoSecrets(t *testing.T) {
	ctx := context.Background()

	// Malformed YAML carrying a secret: the parse error must not echo it.
	malformed := "transport:\n  $type: shadowsocks\n  secret: SUPER_SECRET_PW_999\n  broken: [unclosed"
	if _, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
		TransportConfig: malformed,
	}, directDialer{}); err == nil {
		t.Fatal("malformed YAML with a secret parsed successfully")
	} else if strings.Contains(err.Error(), "SUPER_SECRET_PW_999") {
		t.Fatalf("malformed YAML error leaked the secret: %v", err)
	}

	// Failing websocket dial whose dialer error quotes the secret URL: the
	// outbound error must be sanitized.
	wsSecretConfig := "$type: shadowsocks\ncipher: chacha20-ietf-poly1305\nsecret: SECRET_SS_KEY\nendpoint:\n  $type: websocket\n  url: wss://example.com/secret-token?key=XYZ123"
	out, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
		TransportConfig: wsSecretConfig,
	}, secretURLDialer{})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9")); err == nil {
		t.Fatal("websocket dial with a secret URL succeeded")
	} else if strings.Contains(err.Error(), "secret-token") || strings.Contains(err.Error(), "XYZ123") || strings.Contains(err.Error(), "SECRET_SS_KEY") {
		t.Fatalf("dial error leaked the secret URL or key: %v", err)
	}

	// Bare ss:// token inside a failing pipeline: the base64 fragment must
	// not appear in the error.
	ssToken := base64.StdEncoding.EncodeToString([]byte(testMethod + ":" + testPassword))
	if !strings.HasPrefix(ssToken, "Y2hhY2hh") {
		t.Fatalf("test token does not start with the Y2hhY2hh fragment: %s", ssToken)
	}
	pipelineCases := []string{
		fmt.Sprintf("split:2|ss://%s@127.0.0.1:8388|bogus-hop", ssToken),
		fmt.Sprintf("split:2|ss://%s@127.0.0.1:notaport", ssToken),
	}
	for _, pipeline := range pipelineCases {
		if _, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
			TransportConfig: pipeline,
		}, failingDialer{}); err == nil {
			t.Fatalf("pipeline %q parsed successfully", pipeline)
		} else if strings.Contains(err.Error(), "Y2hhY2hh") {
			t.Fatalf("pipeline error leaked the ss:// token: %v", err)
		}
	}
}

// TestRejectNonProxyTopLevelConfigs verifies that a bare transport node
// (tcp/udp/websocket) or a dialer-only pipeline used as transport_config is
// rejected: the top level must be a proxy node (or a pipeline containing a
// proxy hop).
func TestRejectNonProxyTopLevelConfigs(t *testing.T) {
	ctx := context.Background()
	cases := []struct {
		name   string
		config string
	}{
		{"bare tcp", "$type: tcp\nendpoint: 127.0.0.1:8388"},
		{"bare udp", "$type: udp\nendpoint: 127.0.0.1:8388"},
		{"bare websocket", "$type: websocket\nurl: ws://127.0.0.1:8080/tcp"},
		{"dialer-only pipeline split", "split:2"},
		{"dialer-only pipeline tlsfrag", "tlsfrag:1"},
	}
	for _, testCase := range cases {
		t.Run(testCase.name, func(t *testing.T) {
			if _, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
				TransportConfig: testCase.config,
			}, directDialer{}); err == nil {
				t.Fatalf("non-proxy top-level config %q was accepted", testCase.config)
			}
		})
	}
}

// TestTransportModeNetworkRestriction verifies that a tcpudp transport built
// with Network: tcp exposes only the TCP side: Network() reports [tcp] and
// ListenPacket is rejected.
func TestTransportModeNetworkRestriction(t *testing.T) {
	config := strings.Join([]string{
		"transport:",
		"  $type: tcpudp",
		"  tcp:",
		"    $type: shadowsocks",
		"    endpoint: 127.0.0.1:8388",
		"    cipher: chacha20-ietf-poly1305",
		"    secret: anchorSecret",
		"  udp:",
		"    $type: shadowsocks",
		"    endpoint: 127.0.0.1:8388",
		"    cipher: chacha20-ietf-poly1305",
		"    secret: anchorSecret",
		"",
	}, "\n")
	out, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
		TransportConfig: config,
		Network:         option.NetworkList("tcp"),
	}, directDialer{})
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(out.Network(), []string{"tcp"}) {
		t.Fatalf("Network() = %v, want [tcp]", out.Network())
	}
	if _, err := out.ListenPacket(context.Background(), M.ParseSocksaddr("127.0.0.1:9")); err == nil {
		t.Fatal("ListenPacket succeeded despite the tcp-only network restriction")
	}
}

// TestDomainUDPTargetViaDialContext verifies that the UDP side of a basic
// outbound dials through N.Dialer.DialContext with the "udp" network and a
// domain server address, instead of net.ListenPacket.
func TestDomainUDPTargetViaDialContext(t *testing.T) {
	recorder := &recordingDialer{inner: failingDialer{}}
	out, err := newBasicOutbound(t, recorder, "ss.example.com:8388", []string{"udp"}, "")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := out.ListenPacket(context.Background(), M.ParseSocksaddr("1.1.1.1:53")); err == nil {
		t.Fatal("ListenPacket to a domain server succeeded through the sentinel dialer")
	}
	if !slices.Contains(recorder.snapshot(), "udp ss.example.com:8388") {
		t.Fatalf("recording dialer missed the udp dial to the domain server; calls: %v", recorder.snapshot())
	}
}

// TestPrefixSaltEntropyMinimum verifies the prefix entropy floor: with
// aes-128-gcm (salt size 16) a prefix of SaltSize()-3 = 13 bytes is rejected
// while SaltSize()-4 = 12 bytes is accepted.
func TestPrefixSaltEntropyMinimum(t *testing.T) {
	key, err := shadowsocks.NewEncryptionKey("aes-128-gcm", testPassword)
	if err != nil {
		t.Fatal(err)
	}
	if key.SaltSize() != 16 {
		t.Fatalf("aes-128-gcm salt size = %d, test assumes 16", key.SaltSize())
	}
	build := func(prefix string) error {
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			ServerOptions: option.ServerOptions{Server: "127.0.0.1", ServerPort: 8388},
			Method:        "aes-128-gcm",
			Password:      testPassword,
			Prefix:        prefix,
		}, directDialer{})
		return err
	}
	if err := build(strings.Repeat("a", 13)); err == nil {
		t.Fatal("13-byte prefix (SaltSize-3) should be rejected for aes-128-gcm")
	}
	if err := build(strings.Repeat("a", 12)); err != nil {
		t.Fatalf("12-byte prefix (SaltSize-4) should be accepted: %v", err)
	}
}

// TestShadowsocksYAMLStrictFields verifies strict YAML typing of the
// shadowsocks node: non-string prefix/secret are rejected, and a quoted
// secret with surrounding spaces is preserved rather than trimmed.
func TestShadowsocksYAMLStrictFields(t *testing.T) {
	ctx := context.Background()
	cases := []struct {
		name    string
		config  string
		wantErr bool
	}{
		{
			name:    "non-string prefix",
			config:  "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: anchorSecret\nprefix: 123\n",
			wantErr: true,
		},
		{
			name:    "non-string secret",
			config:  "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: 12345\n",
			wantErr: true,
		},
		{
			name:    "secret with surrounding spaces preserved",
			config:  "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: \"  passWithSpaces  \"\n",
			wantErr: false,
		},
	}
	for _, testCase := range cases {
		t.Run(testCase.name, func(t *testing.T) {
			_, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
				TransportConfig: testCase.config,
			}, directDialer{})
			if testCase.wantErr && err == nil {
				t.Fatalf("%s was accepted", testCase.name)
			}
			if !testCase.wantErr && err != nil {
				t.Fatalf("%s was rejected: %v", testCase.name, err)
			}
		})
	}
}

// TestWebsocketHTTPSSchemeAndEndpointOverride verifies that a websocket
// endpoint accepts an https:// URL and that its endpoint field overrides the
// dial destination: the dial goes to 127.0.0.1:19443, not to the URL host.
func TestWebsocketHTTPSSchemeAndEndpointOverride(t *testing.T) {
	ctx := context.Background()
	config := strings.Join([]string{
		"$type: shadowsocks",
		"cipher: chacha20-ietf-poly1305",
		"secret: anchorSecret",
		"endpoint:",
		"  $type: websocket",
		"  url: https://cdn.example.com/ws-path",
		"  endpoint: 127.0.0.1:19443",
		"",
	}, "\n")
	recorder := &recordingDialer{inner: failingDialer{}}
	out, err := outline.NewOutboundWithDialer(ctx, nil, nil, "test", outline.OutlineOptions{
		TransportConfig: config,
	}, recorder)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := out.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9")); err == nil {
		t.Fatal("websocket dial succeeded through the sentinel dialer")
	}
	calls := recorder.snapshot()
	if !slices.Contains(calls, "tcp 127.0.0.1:19443") {
		t.Fatalf("recording dialer missed the endpoint override dial; calls: %v", calls)
	}
	for _, call := range calls {
		if strings.Contains(call, "cdn.example.com") {
			t.Fatalf("dial went to the URL host instead of the endpoint override; calls: %v", calls)
		}
	}
}

// TestYAMLV3CoreSchemaAndMerge verifies YAML 1.2 Core Schema scalar
// classification, merge key handling, duplicate key rejection, binary
// prefix escapes, and multi-document input.
func TestYAMLV3CoreSchemaAndMerge(t *testing.T) {
	t.Run("yaml12 plain strings accepted", func(t *testing.T) {
		values := []string{"yes", "on", "1_000", "2026-12-27", "0b101", "0X1F", "0123", "12:30"}
		for _, val := range values {
			t.Run(val, func(t *testing.T) {
				config := "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: " + val + "\n"
				_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
					TransportConfig: config,
				}, directDialer{})
				if err != nil {
					t.Fatalf("secret %q was rejected: %v", val, err)
				}
			})
		}
	})

	t.Run("yaml12 non-strings rejected", func(t *testing.T) {
		values := []string{"true", "false", "12345", "0x1f", "0o77", ".5", "1e5", "+.inf", ".nan", "~"}
		for _, val := range values {
			t.Run(val, func(t *testing.T) {
				config := "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: " + val + "\n"
				_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
					TransportConfig: config,
				}, directDialer{})
				if err == nil {
					t.Fatalf("secret %q was accepted, should be rejected", val)
				}
			})
		}
	})

	t.Run("non-string keys rejected", func(t *testing.T) {
		configs := []string{
			"$type: shadowsocks\n123: bad\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: test\n",
			"$type: shadowsocks\ntrue: bad\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: test\n",
		}
		for _, config := range configs {
			_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
				TransportConfig: config,
			}, directDialer{})
			if err == nil {
				t.Fatal("non-string key was accepted")
			}
			if !strings.Contains(err.Error(), "non-string mapping key") {
				t.Fatalf("error %v is not the non-string key rejection", err)
			}
		}
	})

	t.Run("explicit key wins over trailing merge", func(t *testing.T) {
		config := "base: &base\n  endpoint: nonsense\n  secret: true\n$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: validSecret\n<<: *base\n"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err != nil {
			t.Fatalf("explicit key over merge was rejected: %v", err)
		}
	})

	t.Run("duplicate secret key rejected", func(t *testing.T) {
		config := "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: first\nsecret: second\n"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err == nil {
			t.Fatal("duplicate secret key was accepted")
		}
	})

	t.Run("duplicate merge key rejected", func(t *testing.T) {
		config := "base: &base\n  endpoint: 127.0.0.1:8388\n$type: shadowsocks\ncipher: chacha20-ietf-poly1305\nsecret: test\n<<: *base\n<<: *base\n"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err == nil {
			t.Fatal("duplicate merge key was accepted")
		}
	})

	t.Run("quoted merge key rejected", func(t *testing.T) {
		config := "base: &base\n  endpoint: 127.0.0.1:8388\n$type: shadowsocks\ncipher: chacha20-ietf-poly1305\nsecret: test\n\"<<\": *base\n"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err == nil {
			t.Fatal("quoted merge key was accepted")
		}
	})

	t.Run("alias to sequence rejected", func(t *testing.T) {
		config := "list: &list\n  - endpoint: 127.0.0.1:8388\n$type: shadowsocks\ncipher: chacha20-ietf-poly1305\nsecret: test\n<<: *list\n"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err == nil {
			t.Fatal("alias to sequence was accepted")
		}
	})

	t.Run("nul byte rejected", func(t *testing.T) {
		config := "$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: test\x00"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err == nil {
			t.Fatal("NUL byte was accepted")
		}
	})

	t.Run("binary prefix escapes", func(t *testing.T) {
		key := newTestKey(t)
		prefixes := []string{`"\x97\xa7\x01\x00"`, `"\u0097\u00a7\u0001\x00"`}
		want := []byte{0x97, 0xa7, 0x01, 0x00}
		for _, prefix := range prefixes {
			t.Run(prefix, func(t *testing.T) {
				tcpServer := startRawTCPEcho(t, key.SaltSize())
				config := fmt.Sprintf("$type: shadowsocks\nendpoint: %s\ncipher: chacha20-ietf-poly1305\nsecret: %s\nprefix: %s\n", tcpServer.addr(), testPassword, prefix)
				out, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
					TransportConfig: config,
				}, directDialer{})
				if err != nil {
					t.Fatalf("build failed: %v", err)
				}
				conn, err := out.DialContext(context.Background(), N.NetworkTCP, M.ParseSocksaddr("127.0.0.1:9"))
				if err != nil {
					t.Fatalf("dial failed: %v", err)
				}
				conn.Write([]byte("x"))
				if closer, ok := conn.(interface{ CloseWrite() error }); ok {
					closer.CloseWrite()
				}
				readStreamWithDeadline(t, conn, 5*time.Second)
				conn.Close()
				salts := tcpServer.recordedSalts()
				if len(salts) == 0 {
					t.Fatal("no salt recorded")
				}
				if len(salts[0]) < 4 {
					t.Fatalf("salt too short: %x", salts[0])
				}
				if !bytes.Equal(salts[0][:4], want) {
					t.Fatalf("salt starts with %x, want %x", salts[0][:4], want)
				}
			})
		}
	})

	t.Run("multi-document first doc only", func(t *testing.T) {
		config := "---\n$type: shadowsocks\nendpoint: 127.0.0.1:8388\ncipher: chacha20-ietf-poly1305\nsecret: test\n---\nignored: [broken"
		_, err := outline.NewOutboundWithDialer(context.Background(), nil, nil, "test", outline.OutlineOptions{
			TransportConfig: config,
		}, directDialer{})
		if err != nil {
			t.Fatalf("multi-document with valid first doc was rejected: %v", err)
		}
	})
}
