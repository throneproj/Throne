package probe

import (
	"context"
	"errors"
	"fmt"
	"net/netip"
	"time"

	"github.com/sagernet/sing-box/adapter"
	M "github.com/sagernet/sing/common/metadata"
	N "github.com/sagernet/sing/common/network"

	mDNS "github.com/miekg/dns"
)

func locationResolvers(addresses []string) ([]M.Socksaddr, error) {
	servers := make([]M.Socksaddr, 0, len(addresses))
	for _, address := range addresses {
		ip, err := netip.ParseAddr(address)
		if err != nil || ip.Zone() != "" || ip.IsUnspecified() || ip.IsMulticast() {
			return nil, errors.New("expected a DNS server IP address")
		}
		servers = append(servers, M.SocksaddrFrom(ip.Unmap(), 53))
	}
	return servers, nil
}

// Measures the first reply from the location's own DNS servers. No outside name, URL or fallback resolver is needed.
func TunnelDNSLatency(ctx context.Context, outbound adapter.Outbound, addresses []string, timeout time.Duration) *URLTestResult {
	result := &URLTestResult{Tag: outbound.Tag(), Started: time.Now()}
	defer func() { result.Finished = time.Now() }()
	servers, err := locationResolvers(addresses)
	if err != nil || len(servers) == 0 {
		result.Error = errors.New("expected at least one valid tunnel DNS server")
		return result
	}
	if timeout <= 0 {
		timeout = URLTestTimeout
	}
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()

	replies := make(chan error, len(servers))
	for _, server := range servers {
		go func() {
			defer func() {
				if r := recover(); r != nil {
					replies <- fmt.Errorf("tunnel DNS probe panicked: %v", r)
				}
			}()
			replies <- dnsRoundTrip(ctx, outbound, server)
		}()
	}
	for range servers {
		select {
		case err = <-replies:
		case <-ctx.Done():
		}
		if ctx.Err() != nil {
			result.Error = ctx.Err()
			if errors.Is(result.Error, context.Canceled) {
				result.Error = ErrTestAborted
			}
			return result
		}
		if err == nil {
			// Zero milliseconds is the UI's sentinel for a profile that has not been measured.
			result.Duration = max(time.Since(result.Started), time.Millisecond)
			return result
		}
	}
	result.Error = err
	return result
}

func dnsRoundTrip(ctx context.Context, outbound adapter.Outbound, server M.Socksaddr) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	conn, err := outbound.DialContext(ctx, N.NetworkUDP, server)
	if err != nil {
		return err
	}
	defer conn.Close()
	stop := context.AfterFunc(ctx, func() { _ = conn.Close() })
	defer stop()

	query := new(mDNS.Msg).SetQuestion(".", mDNS.TypeNS)
	query.RecursionDesired = false
	packet, err := query.Pack()
	if err != nil {
		return err
	}
	if _, err = conn.Write(packet); err != nil {
		return err
	}
	var buf [4096]byte
	n, err := conn.Read(buf[:])
	if err != nil {
		return err
	}
	var response mDNS.Msg
	if err = response.Unpack(buf[:n]); err != nil {
		return err
	}
	// Even a refusal to serve the root proves the round trip, but an echo or unrelated datagram does not.
	if !response.Response || response.Id != query.Id || response.Opcode != query.Opcode {
		return errors.New("mismatched tunnel DNS response")
	}
	return nil
}

// A live split tunnel cannot use the disposable probe box's public resolvers or the machine's default resolver.
func TunnelDownload(ctx context.Context, outbound adapter.Outbound, addresses []string, options SpeedTestOptions) *SpeedTestResult {
	res := &SpeedTestResult{Tag: outbound.Tag()}
	servers, err := locationResolvers(addresses)
	if err != nil {
		res.Error = err
		return res
	}
	dialCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	dialer := &probeDialer{dial: tunnelDialWithResolvers(dialCtx, outbound, servers)}
	via := &route{dial: dialer.DialContext, close: dialer.Close}
	options.verifyDownload = true
	res.Error = simpleDownloadTest(ctx, via, res, options)
	return res
}
