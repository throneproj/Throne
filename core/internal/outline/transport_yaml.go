package outline

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/netip"
	"net/url"
	"strconv"
	"strings"
	"sync"

	"golang.getoutline.org/sdk/transport"
	"golang.getoutline.org/sdk/transport/shadowsocks"
	"golang.getoutline.org/sdk/x/configurl"
	"golang.getoutline.org/sdk/x/websocket"
	"gopkg.in/yaml.v2"
)

// builtNode is the compiled result of one transport configuration.
type builtNode struct {
	// endpointAddr is the fixed "host:port" destination of the node, empty
	// when the node dials arbitrary destinations.
	endpointAddr string
	// stream is the TCP path; nil when the node has none.
	stream transport.StreamDialer
	// packet is the UDP path; nil when the node has none.
	packet func(ctx context.Context) (net.PacketConn, error)
	// networks lists the networks the node enables, in tcp/udp order.
	networks []string
}

// buildTransportConfig compiles a transport_config string: either a configurl
// pipeline, a YAML/JSON mapping with a top-level transport: key, or a direct
// transport node mapping with $type:.
func buildTransportConfig(ctx context.Context, bridge *dialerBridge, text string) (*builtNode, error) {
	trimmed := strings.TrimSpace(text)
	if trimmed == "" {
		return nil, errors.New("outline: empty transport config")
	}
	// Detect structured YAML/JSON config before parsing: a mapping that fails
	// to parse (or parses to nothing structured) must never fall through to
	// the configurl pipeline path, which would echo raw config text into
	// errors and logs.
	looksLikeStructuredConfig := strings.Contains(trimmed, "\n") || strings.HasPrefix(trimmed, "{") || strings.Contains(trimmed, "transport:") || strings.Contains(trimmed, "$type:")
	var raw map[interface{}]interface{}
	if err := yaml.Unmarshal([]byte(trimmed), &raw); err != nil {
		if looksLikeStructuredConfig {
			return nil, errors.New("outline: invalid YAML transport config")
		}
		raw = nil
	} else if looksLikeStructuredConfig && raw == nil {
		return nil, errors.New("outline: invalid YAML transport config")
	}
	if raw != nil {
		node, err := normalizeYAMLMap(raw)
		if err != nil {
			return nil, err
		}
		if transportValue, ok := node["transport"]; ok {
			switch value := transportValue.(type) {
			case string:
				built, err := buildPipelineTransport(ctx, bridge, value)
				if err != nil {
					return nil, sanitizeError(err)
				}
				return built, nil
			case map[string]interface{}:
				built, err := buildNodeTransport(ctx, bridge, value, true)
				if err != nil {
					return nil, sanitizeError(err)
				}
				return built, nil
			default:
				return nil, errors.New("outline: transport config: 'transport' must be a string or a mapping")
			}
		}
		if _, ok := node["$type"]; ok {
			built, err := buildNodeTransport(ctx, bridge, node, true)
			if err != nil {
				return nil, sanitizeError(err)
			}
			return built, nil
		}
		return nil, errors.New("outline: transport config: mapping requires a 'transport' or '$type' key")
	}
	// Not a YAML mapping: treat the whole string as a configurl pipeline.
	built, err := buildPipelineTransport(ctx, bridge, trimmed)
	if err != nil {
		return nil, sanitizeError(err)
	}
	return built, nil
}

// normalizeYAMLMap recursively converts yaml.v2's generic mappings into
// map[string]interface{} so node fields can be read by name.
func normalizeYAMLMap(raw map[interface{}]interface{}) (map[string]interface{}, error) {
	node := make(map[string]interface{}, len(raw))
	for key, value := range raw {
		name, ok := key.(string)
		if !ok {
			return nil, errors.New("outline: transport config: non-string mapping key")
		}
		normalized, err := normalizeYAMLValue(value)
		if err != nil {
			return nil, err
		}
		node[name] = normalized
	}
	return node, nil
}

func normalizeYAMLValue(value interface{}) (interface{}, error) {
	switch typed := value.(type) {
	case map[interface{}]interface{}:
		return normalizeYAMLMap(typed)
	case []interface{}:
		normalized := make([]interface{}, len(typed))
		for index, item := range typed {
			normalizedItem, err := normalizeYAMLValue(item)
			if err != nil {
				return nil, err
			}
			normalized[index] = normalizedItem
		}
		return normalized, nil
	default:
		return value, nil
	}
}

func buildNodeTransport(ctx context.Context, bridge *dialerBridge, node map[string]interface{}, requireProxy bool) (*builtNode, error) {
	typeName, _ := node["$type"].(string)
	if requireProxy && typeName != "shadowsocks" && typeName != "tcpudp" {
		return nil, fmt.Errorf("outline: top-level transport $type %q is not a proxy (must be shadowsocks or tcpudp)", typeName)
	}
	switch typeName {
	case "tcpudp":
		return buildTCPUDPNode(ctx, bridge, node)
	case "shadowsocks":
		return buildShadowsocksNode(ctx, bridge, node)
	case "websocket":
		return buildWebsocketNode(ctx, bridge, node)
	case "tcp":
		return buildTCPNode(bridge, node)
	case "udp":
		return buildUDPNode(bridge, node)
	case "":
		return nil, errors.New("outline: transport node requires a $type")
	default:
		return nil, fmt.Errorf("outline: unknown transport $type %q", typeName)
	}
}

func nodeMap(value interface{}, what string) (map[string]interface{}, error) {
	node, ok := value.(map[string]interface{})
	if !ok {
		return nil, fmt.Errorf("outline: %s must be a transport node mapping", what)
	}
	return node, nil
}

func stringField(node map[string]interface{}, name string) string {
	value, _ := node[name].(string)
	return strings.TrimSpace(value)
}

// buildTCPUDPNode combines an optional tcp stream node and an optional udp
// packet node; at least one must be set, and the enabled networks are tracked
// accurately.
func buildTCPUDPNode(ctx context.Context, bridge *dialerBridge, node map[string]interface{}) (*builtNode, error) {
	built := &builtNode{}
	if raw, ok := node["tcp"]; ok {
		child, err := nodeMap(raw, "tcpudp tcp")
		if err != nil {
			return nil, err
		}
		tcpNode, err := buildNodeTransport(ctx, bridge, child, true)
		if err != nil {
			return nil, fmt.Errorf("outline: tcpudp tcp: %w", err)
		}
		if tcpNode.stream == nil {
			return nil, errors.New("outline: tcpudp tcp: node provides no stream transport")
		}
		built.stream = tcpNode.stream
		built.networks = append(built.networks, "tcp")
	}
	if raw, ok := node["udp"]; ok {
		child, err := nodeMap(raw, "tcpudp udp")
		if err != nil {
			return nil, err
		}
		udpNode, err := buildNodeTransport(ctx, bridge, child, true)
		if err != nil {
			return nil, fmt.Errorf("outline: tcpudp udp: %w", err)
		}
		if udpNode.packet == nil {
			return nil, errors.New("outline: tcpudp udp: node provides no packet transport")
		}
		built.packet = udpNode.packet
		built.networks = append(built.networks, "udp")
	}
	if len(built.networks) == 0 {
		return nil, errors.New("outline: tcpudp requires at least one of tcp/udp")
	}
	return built, nil
}

// buildShadowsocksNode builds a shadowsocks transport. The endpoint is either
// a "host:port" string reached through the bridge, or a nested transport node
// mapping with a fixed endpoint. TCP applies shadowsocks.NewPrefixSaltGenerator
// for the prefix; UDP wraps the connected conn with prefixPacketConn when a
// prefix is set, so TCP and UDP prefixes both work cleanly.
func buildShadowsocksNode(ctx context.Context, bridge *dialerBridge, node map[string]interface{}) (*builtNode, error) {
	cipher := stringField(node, "cipher")
	if cipher == "" {
		cipher = stringField(node, "method")
	}
	secret := ""
	if raw, exists := node["secret"]; exists && raw != nil {
		str, ok := raw.(string)
		if !ok {
			return nil, errors.New("outline: shadowsocks secret must be a string")
		}
		secret = str
	}
	if secret == "" {
		if raw, exists := node["password"]; exists && raw != nil {
			str, ok := raw.(string)
			if !ok {
				return nil, errors.New("outline: shadowsocks secret must be a string")
			}
			secret = str
		}
	}
	if cipher == "" {
		return nil, errors.New("outline: shadowsocks requires cipher (or method)")
	}
	if secret == "" {
		return nil, errors.New("outline: shadowsocks requires secret (or password)")
	}
	key, err := shadowsocks.NewEncryptionKey(normalizeCipher(cipher), secret)
	if err != nil {
		return nil, fmt.Errorf("outline: shadowsocks: %w", err)
	}
	var prefixRaw string
	if rawPrefix, exists := node["prefix"]; exists && rawPrefix != nil {
		str, ok := rawPrefix.(string)
		if !ok {
			return nil, errors.New("outline: shadowsocks prefix must be a string")
		}
		prefixRaw = str
	}
	prefix, err := decodeOutlinePrefix(prefixRaw)
	if err != nil {
		return nil, fmt.Errorf("outline: shadowsocks: %w", err)
	}
	if len(prefix) > 0 {
		if err := validatePrefixLength(prefix, key); err != nil {
			return nil, fmt.Errorf("outline: shadowsocks: %w", err)
		}
	}

	var endpointAddr string
	var streamEndpoint transport.StreamEndpoint
	var packetConn func(ctx context.Context) (net.Conn, error)
	switch value := node["endpoint"].(type) {
	case string:
		endpointAddr = strings.TrimSpace(value)
		if endpointAddr == "" {
			return nil, errors.New("outline: shadowsocks requires endpoint")
		}
		if _, _, err := net.SplitHostPort(endpointAddr); err != nil {
			return nil, fmt.Errorf("outline: shadowsocks endpoint %q: %w", endpointAddr, err)
		}
		streamEndpoint = &transport.StreamDialerEndpoint{Dialer: bridge, Address: endpointAddr}
		packetConn = func(ctx context.Context) (net.Conn, error) {
			return bridge.DialPacket(ctx, endpointAddr)
		}
	case map[string]interface{}:
		nested, err := buildNodeTransport(ctx, bridge, value, false)
		if err != nil {
			return nil, fmt.Errorf("outline: shadowsocks endpoint: %w", err)
		}
		endpointAddr = nested.endpointAddr
		if endpointAddr == "" {
			return nil, errors.New("outline: shadowsocks endpoint node has no fixed endpoint")
		}
		if nested.stream == nil && nested.packet == nil {
			return nil, errors.New("outline: shadowsocks endpoint node has no stream or packet transport")
		}
		if nested.stream != nil {
			streamEndpoint = &transport.StreamDialerEndpoint{Dialer: nested.stream, Address: endpointAddr}
		}
		if nested.packet != nil {
			packetConn = func(ctx context.Context) (net.Conn, error) {
				pc, err := nested.packet(ctx)
				if err != nil {
					return nil, err
				}
				return packetConnAsConn(pc, endpointAddr)
			}
		}
	default:
		return nil, errors.New("outline: shadowsocks endpoint must be a host:port string or a transport node mapping")
	}

	built := &builtNode{}
	if streamEndpoint != nil {
		streamDialer, err := shadowsocks.NewStreamDialer(streamEndpoint, key)
		if err != nil {
			return nil, fmt.Errorf("outline: shadowsocks: %w", err)
		}
		if len(prefix) > 0 {
			streamDialer.SaltGenerator = shadowsocks.NewPrefixSaltGenerator(prefix)
		}
		built.stream = streamDialer
		built.networks = append(built.networks, "tcp")
	}
	if packetConn != nil {
		built.packet = func(ctx context.Context) (net.PacketConn, error) {
			raw, err := packetConn(ctx)
			if err != nil {
				return nil, err
			}
			return wrapShadowsocksPacketConn(raw, key, prefix), nil
		}
		built.networks = append(built.networks, "udp")
	}
	return built, nil
}

// buildWebsocketNode builds a websocket transport from a ws://, wss://,
// http:// or https:// url (http/https normalize to ws/wss). The underlying
// TCP connection to the websocket server always goes through the N.Dialer
// bridge (transport.StreamDialerEndpoint), never a default dialer. An
// optional endpoint field overrides the default host:port destination.
func buildWebsocketNode(ctx context.Context, bridge *dialerBridge, node map[string]interface{}) (*builtNode, error) {
	urlText := stringField(node, "url")
	if urlText == "" {
		return nil, errors.New("outline: websocket requires url")
	}
	parsed, err := url.Parse(urlText)
	if err != nil || (parsed.Scheme != "ws" && parsed.Scheme != "wss" && parsed.Scheme != "http" && parsed.Scheme != "https") || parsed.Host == "" {
		return nil, fmt.Errorf("outline: websocket: invalid url %s (expected ws://host[:port][/path] or wss://host[:port][/path])", sanitizeURL(urlText))
	}
	wsURL := *parsed
	switch wsURL.Scheme {
	case "http":
		wsURL.Scheme = "ws"
	case "https":
		wsURL.Scheme = "wss"
	}
	normalizedURL := wsURL.String()
	port := parsed.Port()
	if port == "" {
		if wsURL.Scheme == "wss" {
			port = "443"
		} else {
			port = "80"
		}
	}
	hostPort := net.JoinHostPort(parsed.Hostname(), port)
	var endpoint transport.StreamEndpoint
	switch value := node["endpoint"].(type) {
	case nil:
		endpoint = &transport.StreamDialerEndpoint{Dialer: bridge, Address: hostPort}
	case string:
		addr := strings.TrimSpace(value)
		if addr == "" {
			return nil, errors.New("outline: websocket requires endpoint")
		}
		if _, _, err := net.SplitHostPort(addr); err != nil {
			return nil, fmt.Errorf("outline: websocket endpoint %q: %w", addr, err)
		}
		hostPort = addr
		endpoint = &transport.StreamDialerEndpoint{Dialer: bridge, Address: hostPort}
	case map[string]interface{}:
		nested, err := buildNodeTransport(ctx, bridge, value, false)
		if err != nil {
			return nil, fmt.Errorf("outline: websocket endpoint: %w", err)
		}
		if nested.endpointAddr == "" || nested.stream == nil {
			return nil, errors.New("outline: websocket endpoint node has no fixed stream endpoint")
		}
		hostPort = nested.endpointAddr
		endpoint = &transport.StreamDialerEndpoint{Dialer: nested.stream, Address: hostPort}
	default:
		return nil, errors.New("outline: websocket endpoint must be a host:port string or a transport node mapping")
	}
	streamConnect, err := websocket.NewStreamEndpoint(normalizedURL, endpoint)
	if err != nil {
		return nil, sanitizeError(fmt.Errorf("outline: websocket %s: %w", sanitizeURL(urlText), err))
	}
	packetConnect, err := websocket.NewPacketEndpoint(normalizedURL, endpoint)
	if err != nil {
		return nil, sanitizeError(fmt.Errorf("outline: websocket %s: %w", sanitizeURL(urlText), err))
	}
	stream := transport.FuncStreamDialer(func(ctx context.Context, _ string) (transport.StreamConn, error) {
		conn, err := streamConnect(ctx)
		if err != nil {
			return nil, sanitizeError(err)
		}
		return conn, nil
	})
	packet := func(ctx context.Context) (net.PacketConn, error) {
		conn, err := packetConnect(ctx)
		if err != nil {
			return nil, sanitizeError(err)
		}
		return &fixedPacketConn{Conn: conn}, nil
	}
	return &builtNode{
		endpointAddr: hostPort,
		stream:       stream,
		packet:       packet,
		networks:     []string{"tcp", "udp"},
	}, nil
}

// buildTCPNode builds a fixed-destination TCP transport.
func buildTCPNode(bridge *dialerBridge, node map[string]interface{}) (*builtNode, error) {
	endpoint := stringField(node, "endpoint")
	if endpoint == "" {
		return nil, errors.New("outline: tcp requires endpoint")
	}
	if _, _, err := net.SplitHostPort(endpoint); err != nil {
		return nil, fmt.Errorf("outline: tcp endpoint %q: %w", endpoint, err)
	}
	return &builtNode{
		endpointAddr: endpoint,
		stream: transport.FuncStreamDialer(func(ctx context.Context, _ string) (transport.StreamConn, error) {
			return bridge.DialStream(ctx, endpoint)
		}),
		networks: []string{"tcp"},
	}, nil
}

// buildUDPNode builds a fixed-destination UDP transport.
func buildUDPNode(bridge *dialerBridge, node map[string]interface{}) (*builtNode, error) {
	endpoint := stringField(node, "endpoint")
	if endpoint == "" {
		return nil, errors.New("outline: udp requires endpoint")
	}
	if _, _, err := net.SplitHostPort(endpoint); err != nil {
		return nil, fmt.Errorf("outline: udp endpoint %q: %w", endpoint, err)
	}
	packet := func(ctx context.Context) (net.PacketConn, error) {
		conn, err := bridge.DialPacket(ctx, endpoint)
		if err != nil {
			return nil, err
		}
		return &fixedPacketConn{Conn: conn}, nil
	}
	return &builtNode{
		endpointAddr: endpoint,
		packet:       packet,
		networks:     []string{"udp"},
	}, nil
}

// buildPipelineTransport compiles a configurl pipeline string. Pipelines
// describe the stream (TCP) stack; the UDP path needs the YAML tcpudp form.
func buildPipelineTransport(ctx context.Context, bridge *dialerBridge, text string) (*builtNode, error) {
	cfg, err := configurl.ParseConfig(text)
	if err != nil || cfg == nil {
		return nil, fmt.Errorf("outline: transport config %s: invalid pipeline syntax", sanitizePipeline(text))
	}
	foundProxyHop := false
	for cur := cfg; cur != nil; cur = cur.BaseConfig {
		switch strings.ToLower(cur.URL.Scheme) {
		case "ss", "socks5", "httpconnect", "h2connect", "h3connect":
			foundProxyHop = true
		}
	}
	if !foundProxyHop {
		return nil, errors.New("outline: transport pipeline requires at least one proxy hop (ss, socks5, httpconnect, h2connect, or h3connect)")
	}
	registry := newConfigurlRegistry(bridge)
	stream, err := configurl.NewFromConfig[transport.StreamDialer](ctx, registry, cfg)
	if err != nil {
		return nil, fmt.Errorf("outline: transport config %s: %s", sanitizePipeline(text), sanitizeError(err))
	}
	return &builtNode{
		stream:   stream,
		networks: []string{"tcp"},
	}, nil
}

// sanitizePipeline renders a configurl pipeline for errors and logs with the
// secrets removed.
func sanitizePipeline(text string) string {
	if sanitized, err := configurl.SanitizeConfig(text); err == nil {
		return sanitized
	}
	return "<configurl>"
}

// sanitizeError scrubs credentials and URL secrets from an error message so
// wrapped errors never leak them: URL userinfo (up to the last @ inside the
// authority) becomes REDACTED, bare ss:// tokens become ss://REDACTED, and
// ws/wss/http/https path, query and fragment segments become /<redacted>.
// The returned error is a fresh errors.New: secret-bearing wrapped chains are
// intentionally dropped.
func sanitizeError(err error) error {
	if err == nil {
		return nil
	}
	scrubbed := scrubSecrets(err.Error())
	if scrubbed == err.Error() {
		return err
	}
	return errors.New(scrubbed)
}

// scrubSecrets removes credentials and URL secrets from a rendered message.
func scrubSecrets(msg string) string {
	var out strings.Builder
	out.Grow(len(msg))
	for i := 0; i < len(msg); {
		sep := strings.Index(msg[i:], "://")
		if sep < 0 {
			out.WriteString(msg[i:])
			break
		}
		sep += i
		schemeStart := sep
		for schemeStart > i && isURLSchemeByte(msg[schemeStart-1]) {
			schemeStart--
		}
		scheme := strings.ToLower(msg[schemeStart:sep])
		body := msg[sep+3:]
		authEnd := strings.IndexAny(body, "/?# \t\r\n\"'")
		var authority, bodyRest string
		if authEnd < 0 {
			authority = body
			bodyRest = ""
		} else {
			authority = body[:authEnd]
			bodyRest = body[authEnd:]
		}
		authEndPos := sep + 3 + len(authority)
		at := -1
		if scheme != "" {
			at = strings.LastIndexByte(authority, '@')
		}
		if at >= 0 {
			// URL userinfo: replace it with REDACTED, keeping the last @
			// inside the authority so passwords containing @ are fully
			// scrubbed; also scrub the path when the scheme is one of the
			// websocket/http families.
			out.WriteString(msg[i:schemeStart])
			out.WriteString(scheme)
			out.WriteString("://REDACTED@")
			out.WriteString(authority[at+1:])
			i = authEndPos
			if (scheme == "ws" || scheme == "wss" || scheme == "http" || scheme == "https") && len(bodyRest) > 0 && (bodyRest[0] == '/' || bodyRest[0] == '?' || bodyRest[0] == '#') {
				end := 0
				for end < len(bodyRest) && !isURLPathBoundaryByte(bodyRest[end]) {
					end++
				}
				out.WriteString("/<redacted>")
				i = authEndPos + end
			}
			continue
		}
		if scheme == "ss" && sep+3 < len(msg) && isSSBareChar(msg[sep+3]) {
			// Bare ss:// token without userinfo: redact the whole token.
			run := sep + 3
			for run < len(msg) && isSSBareChar(msg[run]) {
				run++
			}
			out.WriteString(msg[i:schemeStart])
			out.WriteString("ss://REDACTED")
			i = run
			continue
		}
		if (scheme == "ws" || scheme == "wss" || scheme == "http" || scheme == "https") && len(bodyRest) > 0 && (bodyRest[0] == '/' || bodyRest[0] == '?' || bodyRest[0] == '#') {
			// Websocket/http path, query or fragment: keep scheme://host[:port]
			// and replace the rest with /<redacted>.
			end := 0
			for end < len(bodyRest) && !isURLPathBoundaryByte(bodyRest[end]) {
				end++
			}
			out.WriteString(msg[i:schemeStart])
			out.WriteString(scheme)
			out.WriteString("://")
			out.WriteString(authority)
			out.WriteString("/<redacted>")
			i = authEndPos + end
			continue
		}
		// Nothing to scrub at this URL: copy it through unchanged.
		out.WriteString(msg[i:authEndPos])
		i = authEndPos
	}
	return out.String()
}

// isURLSchemeByte reports whether ch may appear in a URL scheme.
func isURLSchemeByte(ch byte) bool {
	return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.'
}

// isSSBareChar reports whether ch may appear in a bare ss:// token.
func isSSBareChar(ch byte) bool {
	return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' || ch == '=' || ch == '_' || ch == '%' || ch == '-'
}

// isURLPathBoundaryByte reports whether ch terminates a URL path, query or
// fragment for redaction purposes (whitespace or quotes).
func isURLPathBoundaryByte(ch byte) bool {
	return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '"' || ch == '\''
}

// redactSSUserInfo scrubs credentials from upstream configurl errors, which
// can embed the raw ss:// URI on parse failure.
func redactSSUserInfo(msg string) string {
	return scrubSecrets(msg)
}

// sanitizeURL reduces a URL to scheme://host so errors and logs never leak
// paths, query strings, userinfo or fragments.
func sanitizeURL(raw string) string {
	parsed, err := url.Parse(raw)
	if err != nil || parsed.Scheme == "" || parsed.Host == "" {
		return "<invalid url>"
	}
	return scrubSecrets(parsed.Scheme + "://" + parsed.Host)
}

// datagramBufPool recycles maxDatagramSize read buffers for packet reads so
// ReadFrom does not allocate a buffer per datagram.
var datagramBufPool = sync.Pool{New: func() any { b := make([]byte, maxDatagramSize); return &b }}

// fixedPacketConn presents a connected net.Conn with a fixed remote as the
// net.PacketConn expected by the packet paths: every WriteTo moves one
// datagram to the fixed destination and every ReadFrom receives exactly one
// datagram (no splitting across ReadFrom calls).
type fixedPacketConn struct {
	net.Conn
}

func (c *fixedPacketConn) WriteTo(b []byte, _ net.Addr) (int, error) {
	return c.Conn.Write(b)
}

func (c *fixedPacketConn) ReadFrom(b []byte) (int, net.Addr, error) {
	bufPtr := datagramBufPool.Get().(*[]byte)
	defer datagramBufPool.Put(bufPtr)
	n, err := c.Conn.Read(*bufPtr)
	copied := copy(b, (*bufPtr)[:n])
	if copied < n {
		return copied, c.Conn.RemoteAddr(), io.ErrShortBuffer
	}
	return copied, c.Conn.RemoteAddr(), err
}

// packetConnAsConn presents a fixed-destination net.PacketConn as a
// connected net.Conn so it can feed the shadowsocks packet framing.
func packetConnAsConn(pc net.PacketConn, addr string) (net.Conn, error) {
	remote, err := transport.MakeNetAddr("udp", addr)
	if err != nil {
		pc.Close()
		return nil, err
	}
	return &datagramConn{pc: pc, remote: remote}, nil
}

// encodeSocksAddr renders addr as an RFC1928-style SOCKS5 address header:
// 1-byte address type (IPv4 0x01, FQDN 0x03, IPv6 0x04), the address bytes
// and a big-endian uint16 port.
func encodeSocksAddr(addr net.Addr) ([]byte, error) {
	host, portStr, err := net.SplitHostPort(addr.String())
	if err != nil {
		return nil, err
	}
	portNum, err := strconv.ParseUint(portStr, 10, 16)
	if err != nil {
		return nil, err
	}
	head := make([]byte, 0, 19)
	if ip, parseErr := netip.ParseAddr(host); parseErr == nil {
		if ip.Is4() {
			ip4 := ip.As4()
			head = append(head, 0x01)
			head = append(head, ip4[:]...)
		} else if ip.Is6() {
			ip6 := ip.As16()
			head = append(head, 0x04)
			head = append(head, ip6[:]...)
		} else {
			return nil, fmt.Errorf("outline: unsupported address %q", host)
		}
	} else {
		if len(host) > 255 {
			return nil, errors.New("outline: domain name too long")
		}
		head = append(head, 0x03)
		head = append(head, byte(len(host)))
		head = append(head, host...)
	}
	var portBuf [2]byte
	binary.BigEndian.PutUint16(portBuf[:], uint16(portNum))
	return append(head, portBuf[:]...), nil
}

// decodeSocksAddr parses an RFC1928-style SOCKS5 address header from a
// decrypted datagram, returning the source address and the remaining payload.
func decodeSocksAddr(pkt []byte) (net.Addr, []byte, error) {
	if len(pkt) < 3 {
		return nil, nil, errors.New("outline: short socks address header")
	}
	var (
		addr   net.Addr
		offset int
	)
	switch pkt[0] {
	case 0x01:
		if len(pkt) < 7 {
			return nil, nil, errors.New("outline: short ipv4 socks address")
		}
		addr = &net.UDPAddr{IP: net.IPv4(pkt[1], pkt[2], pkt[3], pkt[4]), Port: int(binary.BigEndian.Uint16(pkt[5:7]))}
		offset = 7
	case 0x03:
		domainLen := int(pkt[1])
		if len(pkt) < 4+domainLen {
			return nil, nil, errors.New("outline: short domain socks address")
		}
		host := string(pkt[2 : 2+domainLen])
		port := int(binary.BigEndian.Uint16(pkt[2+domainLen : 4+domainLen]))
		parsed, err := transport.MakeNetAddr("udp", net.JoinHostPort(host, strconv.Itoa(port)))
		if err != nil {
			return nil, nil, err
		}
		addr = parsed
		offset = 4 + domainLen
	case 0x04:
		if len(pkt) < 19 {
			return nil, nil, errors.New("outline: short ipv6 socks address")
		}
		addr = &net.UDPAddr{IP: net.IP(pkt[1:17]), Port: int(binary.BigEndian.Uint16(pkt[17:19]))}
		offset = 19
	default:
		return nil, nil, fmt.Errorf("outline: unknown socks address type 0x%02x", pkt[0])
	}
	return addr, pkt[offset:], nil
}

// wrapShadowsocksPacketConn applies shadowsocks UDP framing to a connected
// datagram conn to the shadowsocks server. With a prefix the salt is
// prefix||random via prefixPacketConn; without one the SDK packet conn
// provides the framing directly.
func wrapShadowsocksPacketConn(raw net.Conn, key *shadowsocks.EncryptionKey, prefix []byte) net.PacketConn {
	if len(prefix) == 0 {
		return shadowsocks.NewPacketConn(raw, key)
	}
	return &prefixPacketConn{
		Conn:          raw,
		key:           key,
		saltGenerator: shadowsocks.NewPrefixSaltGenerator(prefix),
	}
}

// prefixPacketConn wraps a connected datagram conn with shadowsocks UDP
// framing whose salt starts with a fixed prefix: WriteTo prepends the
// RFC1928 address header and packs one packet with PackSalt, ReadFrom
// unpacks exactly one packet with Unpack and decodes the source address.
type prefixPacketConn struct {
	net.Conn
	key           *shadowsocks.EncryptionKey
	saltGenerator shadowsocks.SaltGenerator
}

func (c *prefixPacketConn) WriteTo(b []byte, addr net.Addr) (int, error) {
	head, err := encodeSocksAddr(addr)
	if err != nil {
		return 0, err
	}
	framed := make([]byte, len(head)+len(b))
	copy(framed, head)
	copy(framed[len(head):], b)
	packet := make([]byte, c.key.SaltSize()+c.key.TagSize()+len(framed))
	packed, err := shadowsocks.PackSalt(packet, framed, c.key, c.saltGenerator)
	if err != nil {
		return 0, err
	}
	if _, err := c.Conn.Write(packed); err != nil {
		return 0, err
	}
	return len(b), nil
}

func (c *prefixPacketConn) ReadFrom(b []byte) (int, net.Addr, error) {
	bufPtr := datagramBufPool.Get().(*[]byte)
	defer datagramBufPool.Put(bufPtr)
	n, err := c.Conn.Read(*bufPtr)
	if err != nil {
		return 0, nil, err
	}
	plaintext, err := shadowsocks.Unpack(nil, (*bufPtr)[:n], c.key)
	if err != nil {
		return 0, nil, err
	}
	srcAddr, payload, err := decodeSocksAddr(plaintext)
	if err != nil {
		return 0, nil, err
	}
	copied := copy(b, payload)
	if copied < len(payload) {
		return copied, srcAddr, io.ErrShortBuffer
	}
	return copied, srcAddr, nil
}
