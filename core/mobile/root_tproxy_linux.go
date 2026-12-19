package mobile

import (
	"math"
	"net/netip"

	E "github.com/sagernet/sing/common/exceptions"
	"golang.org/x/sys/unix"
)

// RootControlTransparentSocket makes the app's socket transparent and, given an address, binds it
// there with SO_REUSEADDR (non-local addresses and ports below 1024 included); the fd stays the
// caller's.
func RootControlTransparentSocket(fd int32, bindAddress string, bindPort int32) error {
	domain, err := unix.GetsockoptInt(int(fd), unix.SOL_SOCKET, unix.SO_DOMAIN)
	if err != nil {
		return E.Cause(err, "get socket domain")
	}
	switch domain {
	case unix.AF_INET:
		if err = unix.SetsockoptInt(int(fd), unix.SOL_IP, unix.IP_TRANSPARENT, 1); err != nil {
			return E.Cause(err, "set IP_TRANSPARENT")
		}
	case unix.AF_INET6:
		if err = unix.SetsockoptInt(int(fd), unix.SOL_IPV6, unix.IPV6_TRANSPARENT, 1); err != nil {
			return E.Cause(err, "set IPV6_TRANSPARENT")
		}
		_ = unix.SetsockoptInt(int(fd), unix.SOL_IP, unix.IP_TRANSPARENT, 1)
	default:
		return E.New("not an IP socket: domain ", domain)
	}
	if bindAddress == "" {
		return nil
	}
	addr, err := netip.ParseAddr(bindAddress)
	if err != nil {
		return E.Cause(err, "parse bind address")
	}
	if bindPort < 0 || bindPort > math.MaxUint16 {
		return E.New("invalid port: ", bindPort)
	}
	addr = addr.WithZone("")
	var sockaddr unix.Sockaddr
	if domain == unix.AF_INET {
		if !addr.Unmap().Is4() {
			return E.New("bind ", addr, " on an IPv4 socket")
		}
		sockaddr = &unix.SockaddrInet4{Port: int(bindPort), Addr: addr.Unmap().As4()}
	} else {
		sockaddr = &unix.SockaddrInet6{Port: int(bindPort), Addr: addr.As16()}
	}
	if err = unix.SetsockoptInt(int(fd), unix.SOL_SOCKET, unix.SO_REUSEADDR, 1); err != nil {
		return E.Cause(err, "set SO_REUSEADDR")
	}
	if err = unix.Bind(int(fd), sockaddr); err != nil {
		return E.Cause(err, "bind ", netip.AddrPortFrom(addr, uint16(bindPort)))
	}
	return nil
}
