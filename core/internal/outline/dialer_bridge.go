package outline

import (
	"context"
	"errors"
	"net"
	"sync"
	"time"

	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"
	"golang.getoutline.org/sdk/transport"
	"golang.getoutline.org/sdk/x/configurl"
)

// maxDatagramSize is the largest UDP datagram size handled by the packet conns.
const maxDatagramSize = 65536

var errPacketListenerNotConnected = errors.New("outline: packet listener has no connection yet")

// dialerBridge adapts an N.Dialer to the Outline SDK transport interfaces.
//
// NETWORK SECURITY INVARIANT: every socket opened by the outline package is
// created through this bridge, i.e. through N.Dialer.DialContext or
// N.Dialer.ListenPacket. The SDK's default net.Dialer based bases
// (transport.TCPDialer, transport.UDPDialer, transport.UDPListener) are never
// used directly; newConfigurlRegistry replaces all three before any component
// is constructed.
type dialerBridge struct {
	dialer N.Dialer
}

var (
	_ transport.StreamDialer   = (*dialerBridge)(nil)
	_ transport.PacketDialer   = (*dialerBridge)(nil)
	_ transport.PacketListener = (*dialerBridge)(nil)
)

// DialStream implements transport.StreamDialer: a TCP stream dialed through
// N.Dialer.DialContext.
func (b *dialerBridge) DialStream(ctx context.Context, raddr string) (transport.StreamConn, error) {
	conn, err := b.dialer.DialContext(ctx, N.NetworkTCP, M.ParseSocksaddr(raddr))
	if err != nil {
		return nil, sanitizeError(err)
	}
	return streamConnAdapter{Conn: conn}, nil
}

// DialPacket implements transport.PacketDialer: a connected datagram conn to
// raddr created through N.Dialer.DialContext.
func (b *dialerBridge) DialPacket(ctx context.Context, raddr string) (net.Conn, error) {
	return b.connectPacket(ctx, raddr)
}

// ListenPacket implements transport.PacketListener: an unbound packet conn
// whose underlying N.Dialer packet conn is created lazily on the first
// WriteTo.
func (b *dialerBridge) ListenPacket(ctx context.Context) (net.PacketConn, error) {
	// The creation ctx is deliberately not cached: the lazy dial below uses a
	// fresh context, so a long-lived listener never dials through a stale one.
	return &lazyPacketConn{dialer: b.dialer}, nil
}

// PacketEndpoint returns a transport.PacketEndpoint bound to addr; its
// ConnectPacket creates the connection through N.Dialer.ListenPacket.
func (b *dialerBridge) PacketEndpoint(addr string) transport.PacketEndpoint {
	return &bridgePacketEndpoint{bridge: b, addr: addr}
}

func (b *dialerBridge) connectPacket(ctx context.Context, raddr string) (net.Conn, error) {
	conn, err := b.dialer.DialContext(ctx, N.NetworkUDP, M.ParseSocksaddr(raddr))
	if err != nil {
		return nil, sanitizeError(err)
	}
	remote, err := transport.MakeNetAddr(N.NetworkUDP, raddr)
	if err != nil {
		remote = conn.RemoteAddr()
	}
	return &connectedPacketConn{Conn: conn, remote: remote}, nil
}

// connectedPacketConn presents a connected net.Conn (a dialled UDP socket)
// as a net.PacketConn and transport.PacketConn.
type connectedPacketConn struct {
	net.Conn
	remote net.Addr
}

// ReadFrom reads exactly one datagram straight into b: excess bytes past
// len(b) are discarded by the underlying socket, datagram boundaries are
// preserved, and no per-read 64 KiB buffer is allocated.
func (c *connectedPacketConn) ReadFrom(b []byte) (int, net.Addr, error) {
	n, err := c.Conn.Read(b)
	return n, c.RemoteAddr(), err
}

// WriteTo writes b as one datagram; the underlying conn is already connected
// to the destination, so the addr argument is ignored.
func (c *connectedPacketConn) WriteTo(b []byte, _ net.Addr) (int, error) {
	return c.Conn.Write(b)
}

func (c *connectedPacketConn) RemoteAddr() net.Addr {
	if c.remote != nil {
		return c.remote
	}
	return c.Conn.RemoteAddr()
}

type bridgePacketEndpoint struct {
	bridge *dialerBridge
	addr   string
}

func (e *bridgePacketEndpoint) ConnectPacket(ctx context.Context) (net.Conn, error) {
	return e.bridge.connectPacket(ctx, e.addr)
}

// streamConnAdapter forwards the half-close methods of the SDK StreamConn
// contract when the underlying net.Conn supports them; a plain conn never
// trips a type-assertion panic.
type streamConnAdapter struct {
	net.Conn
}

func (c streamConnAdapter) CloseRead() error {
	if conn, ok := c.Conn.(interface {
		CloseRead() error
	}); ok {
		return conn.CloseRead()
	}
	return nil
}

func (c streamConnAdapter) CloseWrite() error {
	if conn, ok := c.Conn.(interface {
		CloseWrite() error
	}); ok {
		return conn.CloseWrite()
	}
	return c.Conn.Close()
}

// datagramConn presents a net.PacketConn as a connected net.Conn: every Read
// moves exactly one datagram straight into b, and every Write moves exactly
// one datagram. ReadFrom copies at most len(b) bytes and discards the excess,
// so no tail is ever carried into a later Read and no 64 KiB scratch buffer
// is allocated per read.
type datagramConn struct {
	pc     net.PacketConn
	remote net.Addr
}

func (c *datagramConn) Read(b []byte) (int, error) {
	n, _, err := c.pc.ReadFrom(b)
	if err != nil {
		return n, err
	}
	return n, nil
}

func (c *datagramConn) Write(b []byte) (int, error) {
	return c.pc.WriteTo(b, c.remote)
}

func (c *datagramConn) LocalAddr() net.Addr {
	return c.pc.LocalAddr()
}

func (c *datagramConn) RemoteAddr() net.Addr {
	return c.remote
}

func (c *datagramConn) Close() error {
	return c.pc.Close()
}

func (c *datagramConn) SetDeadline(t time.Time) error {
	if d, ok := c.pc.(interface{ SetDeadline(time.Time) error }); ok {
		return d.SetDeadline(t)
	}
	return nil
}

func (c *datagramConn) SetReadDeadline(t time.Time) error {
	if d, ok := c.pc.(interface{ SetReadDeadline(time.Time) error }); ok {
		return d.SetReadDeadline(t)
	}
	return c.SetDeadline(t)
}

func (c *datagramConn) SetWriteDeadline(t time.Time) error {
	if d, ok := c.pc.(interface{ SetWriteDeadline(time.Time) error }); ok {
		return d.SetWriteDeadline(t)
	}
	return c.SetDeadline(t)
}

// lazyPacketConn backs the bridge PacketListener: the underlying N.Dialer
// packet conn is created on the first WriteTo without holding the mutex
// during the dial, and Close is clean whether or not a connection was ever
// made. No creation ctx is cached: the lazy dial uses a fresh context.
type lazyPacketConn struct {
	mu            sync.Mutex
	dialer        N.Dialer
	conn          net.PacketConn
	closed        bool
	readDeadline  time.Time
	writeDeadline time.Time
}

func (c *lazyPacketConn) WriteTo(b []byte, addr net.Addr) (int, error) {
	c.mu.Lock()
	closed := c.closed
	conn := c.conn
	c.mu.Unlock()
	if closed {
		return 0, net.ErrClosed
	}
	if conn == nil {
		// Dial without holding the mutex and without caching a stale ctx.
		dialed, err := c.dialer.ListenPacket(context.Background(), M.SocksaddrFromNet(addr))
		if err != nil {
			return 0, sanitizeError(err)
		}
		c.mu.Lock()
		if c.closed {
			c.mu.Unlock()
			dialed.Close()
			return 0, net.ErrClosed
		}
		if c.conn == nil {
			c.conn = dialed
			if !c.readDeadline.IsZero() {
				_ = dialed.SetReadDeadline(c.readDeadline)
			}
			if !c.writeDeadline.IsZero() {
				_ = dialed.SetWriteDeadline(c.writeDeadline)
			}
		} else {
			dialed.Close()
			dialed = c.conn
		}
		conn = dialed
		c.mu.Unlock()
	}
	return conn.WriteTo(b, addr)
}

func (c *lazyPacketConn) ReadFrom(b []byte) (int, net.Addr, error) {
	c.mu.Lock()
	conn, closed := c.conn, c.closed
	c.mu.Unlock()
	if conn == nil {
		if closed {
			return 0, nil, net.ErrClosed
		}
		return 0, nil, errPacketListenerNotConnected
	}
	return conn.ReadFrom(b)
}

func (c *lazyPacketConn) LocalAddr() net.Addr {
	c.mu.Lock()
	conn := c.conn
	c.mu.Unlock()
	if conn == nil {
		return &net.UDPAddr{}
	}
	return conn.LocalAddr()
}

func (c *lazyPacketConn) SetDeadline(t time.Time) error {
	if err := c.SetReadDeadline(t); err != nil {
		return err
	}
	return c.SetWriteDeadline(t)
}

func (c *lazyPacketConn) SetReadDeadline(t time.Time) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.readDeadline = t
	if c.conn == nil {
		return nil
	}
	return c.conn.SetReadDeadline(t)
}

func (c *lazyPacketConn) SetWriteDeadline(t time.Time) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.writeDeadline = t
	if c.conn == nil {
		return nil
	}
	return c.conn.SetWriteDeadline(t)
}

func (c *lazyPacketConn) Close() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.closed = true
	if c.conn != nil {
		return c.conn.Close()
	}
	return nil
}

// newConfigurlRegistry builds the configurl registry for pipeline strings.
//
// INVARIANT: configurl.NewRegistry ships default bases backed by the standard
// net.Dialer (transport.TCPDialer, transport.UDPDialer, transport.UDPListener).
// All three are replaced here with the N.Dialer bridge, and only then are the
// built-in component parsers registered, so no pipeline component can ever
// open a socket outside N.Dialer.
func newConfigurlRegistry(bridge *dialerBridge) configurl.MutableRegistry {
	registry := configurl.NewRegistry()
	configurl.RegisterBase[transport.StreamDialer](registry, func(context.Context, configurl.Registry, *configurl.Config) (transport.StreamDialer, error) {
		return bridge, nil
	})
	configurl.RegisterBase[transport.PacketDialer](registry, func(context.Context, configurl.Registry, *configurl.Config) (transport.PacketDialer, error) {
		return bridge, nil
	})
	configurl.RegisterBase[transport.PacketListener](registry, func(context.Context, configurl.Registry, *configurl.Config) (transport.PacketListener, error) {
		return bridge, nil
	})
	configurl.RegisterDefaultTypes(registry)
	return registry
}
