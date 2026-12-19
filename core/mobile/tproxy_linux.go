// Ported from sing-box protocol/redirect/tproxy.go; root sets the privileged socket options.

package mobile

import (
	"context"
	"net"
	"net/netip"
	"os"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/adapter/inbound"
	"github.com/sagernet/sing-box/common/listener"
	"github.com/sagernet/sing-box/common/redir"
	C "github.com/sagernet/sing-box/constant"
	"github.com/sagernet/sing-box/log"
	"github.com/sagernet/sing-box/option"
	tun "github.com/sagernet/sing-tun"
	"github.com/sagernet/sing/common"
	"github.com/sagernet/sing/common/buf"
	"github.com/sagernet/sing/common/control"
	E "github.com/sagernet/sing/common/exceptions"
	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"
	"github.com/sagernet/sing/service"

	"golang.org/x/sys/unix"
)

const (
	rootTProxyType      = "root_tproxy"
	rootTProxyReplyIdle = time.Minute
)

func registerRootTProxy(registry *inbound.Registry, platform PlatformInterface) {
	inbound.Register[option.TProxyInboundOptions](registry, rootTProxyType, func(ctx context.Context, router adapter.Router, logger log.ContextLogger, tag string, options option.TProxyInboundOptions) (adapter.Inbound, error) {
		t := &rootTProxy{
			Adapter:        inbound.NewAdapter(rootTProxyType, tag),
			ctx:            ctx,
			router:         router,
			logger:         logger,
			platform:       platform,
			options:        options,
			networkManager: service.FromContext[adapter.NetworkManager](ctx),
		}
		t.replies.inbound = t
		return t, nil
	})
}

type rootTProxy struct {
	inbound.Adapter
	ctx            context.Context
	router         adapter.Router
	logger         log.ContextLogger
	platform       PlatformInterface
	options        option.TProxyInboundOptions
	networkManager adapter.NetworkManager
	port           uint16
	udpNat         *tun.UDPNat
	tcpListener    net.Listener
	udpConn        *net.UDPConn
	udpAddr        M.Socksaddr
	replies        rootTProxyReplies
	closed         atomic.Bool
}

func (t *rootTProxy) Start(stage adapter.StartStage, scope *adapter.Scope) error {
	if stage != adapter.StartStateStart {
		return nil
	}
	if t.platform == nil {
		return E.New("root_tproxy works only in Android's Root mode")
	}
	if t.options.ListenPort == 0 {
		return E.New("root_tproxy: missing listen_port")
	}
	t.port = t.options.ListenPort
	address := t.options.Listen.Build(netip.IPv6Unspecified())
	networks := t.options.Network.Build()
	scope.Add(t.close)
	if common.Contains(networks, N.NetworkUDP) {
		udpTimeout := C.UDPTimeout
		if t.options.UDPTimeout != 0 {
			udpTimeout = time.Duration(t.options.UDPTimeout)
		}
		var interfaceFinder control.InterfaceFinder
		if t.networkManager != nil {
			interfaceFinder = t.networkManager.InterfaceFinder()
		}
		t.udpNat = tun.NewUDPNat(tun.UDPNatOptions{
			Handler:         t,
			Prepare:         t.preparePacketConnection,
			Timeout:         udpTimeout,
			Mapping:         tun.NATMapping(t.options.UDPMapping),
			Filtering:       tun.NATFiltering(t.options.UDPFiltering),
			MaxSize:         t.options.UDPNATMax,
			InterfaceFinder: interfaceFinder,
		})
		if err := t.udpNat.Start(); err != nil {
			return err
		}
		packetConn, err := t.listen(address, func(listenConfig net.ListenConfig, network, address string) (any, error) {
			return listenConfig.ListenPacket(t.ctx, network, address)
		}, N.NetworkUDP)
		if err != nil {
			return err
		}
		t.udpConn = packetConn.(*net.UDPConn)
		t.udpAddr = M.SocksaddrFromNet(t.udpConn.LocalAddr()).Unwrap()
		t.logger.Info("udp server started at ", t.udpConn.LocalAddr())
		go t.loopUDP()
	}
	if common.Contains(networks, N.NetworkTCP) {
		tcpListener, err := t.listen(address, func(listenConfig net.ListenConfig, network, address string) (any, error) {
			return listenConfig.Listen(t.ctx, network, address)
		}, N.NetworkTCP)
		if err != nil {
			return err
		}
		t.tcpListener = tcpListener.(net.Listener)
		t.logger.Info("tcp server started at ", t.tcpListener.Addr())
		go t.loopTCP()
	}
	return nil
}

// "::" is dual-stack; a kernel without IPv6 sockets gets "0.0.0.0" instead.
func (t *rootTProxy) listen(address netip.Addr, open func(listenConfig net.ListenConfig, network, address string) (any, error), network string) (any, error) {
	listenConfig := net.ListenConfig{Control: func(_, _ string, conn syscall.RawConn) error {
		return control.Raw(conn, func(fd uintptr) error {
			return t.prepareListener(int(fd), network == N.NetworkUDP)
		})
	}}
	if network == N.NetworkTCP {
		if t.options.DisableTCPKeepAlive {
			listenConfig.KeepAlive = -1
			listenConfig.KeepAliveConfig.Enable = false
		} else {
			idle := time.Duration(t.options.TCPKeepAlive)
			if idle == 0 {
				idle = C.TCPKeepAliveInitial
			}
			interval := time.Duration(t.options.TCPKeepAliveInterval)
			if interval == 0 {
				interval = C.TCPKeepAliveInterval
			}
			listenConfig.KeepAliveConfig = net.KeepAliveConfig{Enable: true, Idle: idle, Interval: interval}
		}
	}
	conn, err := open(listenConfig, M.NetworkFromNetAddr(network, address), M.SocksaddrFrom(address, t.port).String())
	if err != nil && address == netip.IPv6Unspecified() {
		fallback := netip.IPv4Unspecified()
		if fallbackConn, fallbackErr := open(listenConfig, M.NetworkFromNetAddr(network, fallback), M.SocksaddrFrom(fallback, t.port).String()); fallbackErr == nil {
			t.logger.Warn("listen on ", address, ": ", err, ", IPv4 only")
			return fallbackConn, nil
		}
	}
	return conn, err
}

func (t *rootTProxy) prepareListener(fd int, udp bool) error {
	if err := t.platform.ControlTransparentSocket(int32(fd), "", 0); err != nil {
		return E.Cause(err, "make listener transparent")
	}
	if !udp {
		return nil
	}
	_ = unix.SetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_RCVBUF, listener.UDPSocketBufferSize())
	if err := unix.SetsockoptInt(fd, unix.SOL_IP, unix.IP_RECVORIGDSTADDR, 1); err != nil {
		return E.Cause(err, "set IP_RECVORIGDSTADDR")
	}
	if domain, _ := unix.GetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_DOMAIN); domain == unix.AF_INET6 {
		if err := unix.SetsockoptInt(fd, unix.SOL_IPV6, unix.IPV6_RECVORIGDSTADDR, 1); err != nil {
			return E.Cause(err, "set IPV6_RECVORIGDSTADDR")
		}
	}
	return nil
}

func (t *rootTProxy) close() error {
	t.closed.Store(true)
	var errs []error
	if t.tcpListener != nil {
		errs = append(errs, t.tcpListener.Close())
	}
	if t.udpConn != nil {
		errs = append(errs, t.udpConn.Close())
	}
	if t.udpNat != nil {
		errs = append(errs, t.udpNat.Close())
	}
	t.replies.close()
	return E.Errors(errs...)
}

func (t *rootTProxy) InterfaceUpdated(ctx context.Context) {
	if t.udpNat != nil {
		t.udpNat.Purge()
	}
}

// A local app or a LAN host can reach the wildcard listener directly; what arrives addressed to the
// listener itself was not redirected.
func (t *rootTProxy) isLoop(destination M.Socksaddr) bool {
	if destination.Port != t.port {
		return false
	}
	addr := destination.Addr
	if addr.IsLoopback() || addr.IsUnspecified() {
		return true
	}
	if t.networkManager == nil {
		return false
	}
	for _, iface := range t.networkManager.InterfaceFinder().Interfaces() {
		for _, prefix := range iface.Addresses {
			if prefix.Addr().Unmap() == addr {
				return true
			}
		}
	}
	return false
}

func (t *rootTProxy) loopTCP() {
	var acceptDelay time.Duration
	for {
		conn, err := t.tcpListener.Accept()
		if err != nil {
			if t.closed.Load() && E.IsClosed(err) {
				return
			}
			//nolint:staticcheck
			if netError, isNetError := err.(net.Error); isNetError && netError.Temporary() {
				if acceptDelay == 0 {
					acceptDelay = 5 * time.Millisecond
				} else {
					acceptDelay = min(2*acceptDelay, time.Second)
				}
				t.logger.Error(err, ", retrying in ", acceptDelay)
				time.Sleep(acceptDelay)
				continue
			}
			t.tcpListener.Close()
			t.logger.Error("tcp listener closed: ", err)
			return
		}
		acceptDelay = 0
		go t.newConnection(conn)
	}
}

func (t *rootTProxy) newConnection(conn net.Conn) {
	var metadata adapter.InboundContext
	metadata.Inbound = t.Tag()
	metadata.InboundType = t.Type()
	metadata.Source = M.SocksaddrFromNet(conn.RemoteAddr()).Unwrap()
	metadata.Destination = M.SocksaddrFromNet(conn.LocalAddr()).Unwrap()
	metadata.OriginDestination = metadata.Destination
	if t.isLoop(metadata.Destination) {
		t.logger.Debug("drop connection from ", metadata.Source, " to the listener itself")
		conn.Close()
		return
	}
	ctx := log.ContextWithNewID(t.ctx)
	t.logger.InfoContext(ctx, "inbound connection from ", metadata.Source)
	t.logger.InfoContext(ctx, "inbound connection to ", metadata.Destination)
	t.router.RouteConnectionEx(ctx, conn, metadata, nil)
}

func (t *rootTProxy) loopUDP() {
	buffer := buf.NewPacket()
	defer buffer.Release()
	oob := make([]byte, 1024)
	for {
		buffer.Reset()
		n, oobN, _, addr, err := t.udpConn.ReadMsgUDPAddrPort(buffer.FreeBytes(), oob)
		if err != nil {
			if t.closed.Load() && E.IsClosed(err) {
				return
			}
			t.udpConn.Close()
			t.logger.Error("udp listener closed: ", err)
			return
		}
		buffer.Truncate(n)
		source := M.SocksaddrFromNetIP(addr).Unwrap()
		origin, err := redir.GetOriginalDestinationFromOOB(oob[:oobN])
		if err != nil {
			t.logger.Warn("process packet from ", source, ": get tproxy destination: ", err)
			continue
		}
		destination := M.SocksaddrFromNetIP(origin).Unwrap()
		if t.isLoop(destination) {
			continue
		}
		t.udpNat.NewPacket([][]byte{buffer.Bytes()}, source, destination, nil)
	}
}

func (t *rootTProxy) preparePacketConnection(source M.Socksaddr, destination M.Socksaddr, userData any) (bool, context.Context, N.PacketWriter, N.CloseHandlerFunc) {
	return true, log.ContextWithNewID(t.ctx), &rootTProxyPacketWriter{
		inbound:     t,
		source:      source.AddrPort(),
		destination: destination.AddrPort(),
	}, nil
}

func (t *rootTProxy) NewPacketConnectionEx(ctx context.Context, conn N.PacketConn, source M.Socksaddr, destination M.Socksaddr, onClose N.CloseHandlerFunc) {
	t.logger.InfoContext(ctx, "inbound packet connection from ", source)
	t.logger.InfoContext(ctx, "inbound packet connection to ", destination)
	var metadata adapter.InboundContext
	metadata.Inbound = t.Tag()
	metadata.InboundType = t.Type()
	metadata.Source = source
	metadata.Destination = destination
	metadata.OriginDestination = t.udpAddr
	t.router.RoutePacketConnectionEx(ctx, conn, metadata, onClose)
}

type rootTProxyPacketWriter struct {
	inbound     *rootTProxy
	source      netip.AddrPort
	destination netip.AddrPort
}

// Replies leave from the address the app sent to, through a socket root bound there.
func (w *rootTProxyPacketWriter) WritePacket(buffer *buf.Buffer, destination M.Socksaddr) error {
	defer buffer.Release()
	from := w.destination
	if destination.IsIP() {
		from = destination.Unwrap().AddrPort()
	}
	conn, err := w.inbound.replies.get(from)
	if err != nil {
		return err
	}
	return common.Error(conn.WriteToUDPAddrPort(buffer.Bytes(), w.source))
}

type rootTProxyReply struct {
	conn     *net.UDPConn
	err      error
	ready    chan struct{}
	lastUsed time.Time
}

// Unconnected reply sockets serve every source, so one per remote address is kept while in use:
// each costs a round trip to root.
type rootTProxyReplies struct {
	inbound *rootTProxy
	access  sync.Mutex
	entries map[netip.AddrPort]*rootTProxyReply
	timer   *time.Timer
	closed  bool
}

func (r *rootTProxyReplies) get(destination netip.AddrPort) (*net.UDPConn, error) {
	r.access.Lock()
	if r.closed {
		r.access.Unlock()
		return nil, net.ErrClosed
	}
	entry, loaded := r.entries[destination]
	if loaded {
		entry.lastUsed = time.Now()
		r.access.Unlock()
		<-entry.ready
		return entry.conn, entry.err
	}
	if r.entries == nil {
		r.entries = make(map[netip.AddrPort]*rootTProxyReply)
	}
	entry = &rootTProxyReply{ready: make(chan struct{}), lastUsed: time.Now()}
	r.entries[destination] = entry
	if r.timer == nil {
		r.timer = time.AfterFunc(rootTProxyReplyIdle, r.expire)
	}
	r.access.Unlock()

	conn, err := r.inbound.openReply(destination)
	r.access.Lock()
	if err == nil && r.closed {
		conn.Close()
		conn, err = nil, net.ErrClosed
	}
	if err != nil && r.entries[destination] == entry {
		delete(r.entries, destination)
	}
	entry.conn, entry.err = conn, err
	close(entry.ready)
	r.access.Unlock()
	return conn, err
}

func (r *rootTProxyReplies) expire() {
	r.access.Lock()
	defer r.access.Unlock()
	if r.closed {
		return
	}
	now := time.Now()
	for destination, entry := range r.entries {
		select {
		case <-entry.ready:
		default:
			continue
		}
		if now.Sub(entry.lastUsed) >= rootTProxyReplyIdle {
			if entry.conn != nil {
				entry.conn.Close()
			}
			delete(r.entries, destination)
		}
	}
	if len(r.entries) > 0 {
		r.timer.Reset(rootTProxyReplyIdle)
	} else {
		r.timer = nil
	}
}

func (r *rootTProxyReplies) close() {
	r.access.Lock()
	defer r.access.Unlock()
	r.closed = true
	if r.timer != nil {
		r.timer.Stop()
		r.timer = nil
	}
	for destination, entry := range r.entries {
		select {
		case <-entry.ready:
			if entry.conn != nil {
				entry.conn.Close()
			}
		default:
		}
		delete(r.entries, destination)
	}
}

func (t *rootTProxy) openReply(destination netip.AddrPort) (*net.UDPConn, error) {
	family := unix.AF_INET6
	if destination.Addr().Is4() {
		family = unix.AF_INET
	}
	fd, err := unix.Socket(family, unix.SOCK_DGRAM|unix.SOCK_CLOEXEC|unix.SOCK_NONBLOCK, unix.IPPROTO_UDP)
	if err != nil {
		return nil, E.Cause(err, "create reply socket")
	}
	if err = t.platform.ControlTransparentSocket(int32(fd), destination.Addr().String(), int32(destination.Port())); err != nil {
		unix.Close(fd)
		return nil, E.Cause(err, "bind reply socket to ", destination)
	}
	file := os.NewFile(uintptr(fd), "root-tproxy-reply")
	conn, err := net.FilePacketConn(file)
	file.Close()
	if err != nil {
		return nil, E.Cause(err, "open reply socket")
	}
	udpConn, isUDP := conn.(*net.UDPConn)
	if !isUDP {
		conn.Close()
		return nil, E.New("reply socket is not UDP")
	}
	return udpConn, nil
}

var (
	_ adapter.Inbound                 = (*rootTProxy)(nil)
	_ adapter.InterfaceUpdateListener = (*rootTProxy)(nil)
	_ N.UDPConnectionHandlerEx        = (*rootTProxy)(nil)
)
