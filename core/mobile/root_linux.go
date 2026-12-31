package mobile

import (
	"bufio"
	"cmp"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	stdlog "log"
	"maps"
	"math"
	"net"
	"net/netip"
	"os"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/sagernet/netlink"
	"github.com/sagernet/netlink/nl"
	E "github.com/sagernet/sing/common/exceptions"
	"golang.org/x/sys/unix"
)

const (
	rootTableTun          = 3022
	rootTableDNS          = 3023
	rootRulePriority      = 8000
	rootRuleNop           = rootRulePriority + 99
	rootUnreachableMetric = math.MaxUint32 & math.MaxInt
	rootAddrGenModeNone   = 1
	rootDefaultTunName    = "ifb9"
	rootMaxWarnings       = 32
	// netd owns bits 0-20 and keeps StrictController state in connmark bits 24-25, 29-31 are vendor
	// and wakeup bits, sing-tun's Android auto-redirect takes 21-23.
	rootMarkTProxy   = 0x04000000
	rootMarkRPFilter = 0x08000000
	// Puts the hold behind rootRuleNop, where the new session's skips lead to it instead of over it.
	rootHoldShift = 100
)

var (
	rootAccess         sync.Mutex
	rootActive         *RootTun
	rootLastName       string
	rootHeld           bool
	rootWarnings       []string
	rootFamilies       = []int{unix.AF_INET, unix.AF_INET6}
	rootTunNamePattern = regexp.MustCompile(`^[A-Za-z0-9_.-]{1,15}$`)
)

type rootUIDRange struct {
	Start uint32 `json:"start"`
	End   uint32 `json:"end"`
}

func (r rootUIDRange) String() string {
	if r.Start == r.End {
		return strconv.FormatUint(uint64(r.Start), 10)
	}
	return strconv.FormatUint(uint64(r.Start), 10) + "-" + strconv.FormatUint(uint64(r.End), 10)
}

type rootTunOptions struct {
	Name             string         `json:"name"`
	MTU              int32          `json:"mtu"`
	Inet4Address     []string       `json:"inet4_address"`
	Inet6Address     []string       `json:"inet6_address"`
	IPv6             bool           `json:"ipv6"`
	CaptureUIDs      []rootUIDRange `json:"capture_uids"`
	ExcludeUIDs      []rootUIDRange `json:"exclude_uids"`
	SelfUIDs         []rootUIDRange `json:"self_uids"`
	DNSAllApps       bool           `json:"dns_all_apps"`
	Tether           bool           `json:"tether"`
	TetherInterfaces []string       `json:"tether_interfaces"`
	BypassInet4      []string       `json:"bypass_inet4"`
	BypassInet6      []string       `json:"bypass_inet6"`
	DefaultNetID     uint32         `json:"default_net_id"`
	SrcInet4         string         `json:"src_inet4"`
	SrcInet6         string         `json:"src_inet6"`
	KillSwitch       bool           `json:"kill_switch"`
	TProxyPort       int32          `json:"tproxy_port"`
	DNSPort          int32          `json:"dns_port"`
}

type rootTunConfig struct {
	name             string
	mtu              int
	inet4Address     []netip.Prefix
	inet6Address     []netip.Prefix
	ipv6             bool
	captureUIDs      []rootUIDRange
	excludeUIDs      []rootUIDRange
	selfUIDs         []rootUIDRange
	dnsAllApps       bool
	tether           bool
	tetherInterfaces []string
	bypass4          []netip.Prefix
	bypass6          []netip.Prefix
	netID            uint32
	src4             netip.Addr
	src6             netip.Addr
	killSwitch       bool
	tproxyPort       uint16
	dnsPort          uint16
}

func rootParseTunOptions(content string) (*rootTunConfig, error) {
	var options rootTunOptions
	if err := json.Unmarshal([]byte(content), &options); err != nil {
		return nil, E.Cause(err, "parse root tun options")
	}
	c := &rootTunConfig{
		ipv6:       options.IPv6,
		dnsAllApps: options.DNSAllApps,
		tether:     options.Tether,
		netID:      options.DefaultNetID,
		killSwitch: options.KillSwitch,
	}
	if options.TProxyPort < 0 || options.TProxyPort > math.MaxUint16 {
		return nil, E.New("invalid tproxy_port: ", options.TProxyPort)
	}
	if options.DNSPort < 0 || options.DNSPort > math.MaxUint16 {
		return nil, E.New("invalid dns_port: ", options.DNSPort)
	}
	c.tproxyPort, c.dnsPort = uint16(options.TProxyPort), uint16(options.DNSPort)
	if c.tproxyPort == 0 {
		c.name, c.mtu = options.Name, int(options.MTU)
		if c.name == "" {
			c.name = rootDefaultTunName
		}
		if !rootTunNamePattern.MatchString(c.name) || c.name == "." || c.name == ".." {
			return nil, E.New("invalid interface name: ", c.name)
		}
		if c.mtu == 0 {
			c.mtu = 1500
		}
		if c.mtu < 68 || c.mtu > math.MaxUint16 {
			return nil, E.New("invalid mtu: ", c.mtu)
		}
		for _, address := range slices.Concat(options.Inet4Address, options.Inet6Address) {
			prefix, err := rootParsePrefix(address, false)
			if err != nil {
				return nil, err
			}
			if prefix.Addr().Is4() {
				c.inet4Address = append(c.inet4Address, prefix)
			} else {
				c.inet6Address = append(c.inet6Address, prefix)
			}
		}
	}
	for _, address := range slices.Concat(options.BypassInet4, options.BypassInet6) {
		prefix, err := rootParsePrefix(address, true)
		if err != nil {
			return nil, err
		}
		if prefix.Addr().Is4() {
			c.bypass4 = append(c.bypass4, prefix)
		} else {
			c.bypass6 = append(c.bypass6, prefix)
		}
	}
	var err error
	if c.captureUIDs, err = rootNormalizeUIDRanges(options.CaptureUIDs); err != nil {
		return nil, err
	}
	if c.excludeUIDs, err = rootNormalizeUIDRanges(options.ExcludeUIDs); err != nil {
		return nil, err
	}
	if c.selfUIDs, err = rootNormalizeUIDRanges(options.SelfUIDs); err != nil {
		return nil, err
	}
	for _, name := range options.TetherInterfaces {
		if !rootValidInterfaceName(name) || name == "lo" || name == c.name || slices.Contains(c.tetherInterfaces, name) {
			continue
		}
		c.tetherInterfaces = append(c.tetherInterfaces, name)
	}
	if options.SrcInet4 != "" {
		addr, parseErr := netip.ParseAddr(options.SrcInet4)
		if parseErr != nil || !addr.Unmap().Is4() {
			return nil, E.New("invalid src_inet4: ", options.SrcInet4)
		}
		c.src4 = addr.Unmap()
	}
	if options.SrcInet6 != "" {
		addr, parseErr := netip.ParseAddr(options.SrcInet6)
		if parseErr != nil || !addr.Is6() || addr.Is4In6() {
			return nil, E.New("invalid src_inet6: ", options.SrcInet6)
		}
		c.src6 = addr.WithZone("")
	}
	return c, nil
}

func rootParsePrefix(content string, masked bool) (netip.Prefix, error) {
	content = strings.TrimSpace(content)
	var prefix netip.Prefix
	if strings.Contains(content, "/") {
		parsed, err := netip.ParsePrefix(content)
		if err != nil {
			return netip.Prefix{}, E.Cause(err, "parse prefix ", content)
		}
		prefix = parsed
	} else {
		addr, err := netip.ParseAddr(content)
		if err != nil {
			return netip.Prefix{}, E.Cause(err, "parse address ", content)
		}
		addr = addr.WithZone("")
		prefix = netip.PrefixFrom(addr, addr.BitLen())
	}
	if prefix.Addr().Is4In6() {
		if prefix.Bits() < 96 {
			return netip.Prefix{}, E.New("invalid prefix: ", content)
		}
		prefix = netip.PrefixFrom(prefix.Addr().Unmap(), prefix.Bits()-96)
	}
	if masked {
		prefix = prefix.Masked()
	}
	return prefix, nil
}

func rootNormalizeUIDRanges(ranges []rootUIDRange) ([]rootUIDRange, error) {
	if len(ranges) == 0 {
		return nil, nil
	}
	sorted := slices.Clone(ranges)
	for _, r := range sorted {
		if r.Start > r.End {
			return nil, E.New("invalid uid range: ", r.Start, "-", r.End)
		}
	}
	slices.SortFunc(sorted, func(a, b rootUIDRange) int {
		return cmp.Compare(a.Start, b.Start)
	})
	merged := sorted[:1]
	for _, r := range sorted[1:] {
		last := &merged[len(merged)-1]
		if last.End == math.MaxUint32 || r.Start <= last.End+1 {
			last.End = max(last.End, r.End)
			continue
		}
		merged = append(merged, r)
	}
	return merged, nil
}

func rootValidInterfaceName(name string) bool {
	if name == "" || len(name) >= unix.IFNAMSIZ || name == "." || name == ".." {
		return false
	}
	return !strings.ContainsAny(name, "/: \t\n")
}

func rootIPNet(prefix netip.Prefix) *net.IPNet {
	return &net.IPNet{IP: prefix.Addr().AsSlice(), Mask: net.CIDRMask(prefix.Bits(), prefix.Addr().BitLen())}
}

func rootWarnf(format string, args ...any) {
	line := fmt.Sprintf(format, args...)
	stdlog.Println("root: " + line)
	rootWarnings = append(rootWarnings, line)
	if len(rootWarnings) > rootMaxWarnings {
		rootWarnings = slices.Delete(rootWarnings, 0, len(rootWarnings)-rootMaxWarnings)
	}
}

func rootWarnOnce(line string) {
	if !slices.Contains(rootWarnings, line) {
		rootWarnf("%s", line)
	}
}

func rootIsNotFound(err error) bool {
	return err != nil && (errors.Is(err, unix.ENOENT) || errors.Is(err, unix.ESRCH))
}

func rootWriteSysctl(path, value string) error {
	file, err := os.OpenFile(path, os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	_, err = file.WriteString(value)
	if closeErr := file.Close(); err == nil {
		err = closeErr
	}
	return err
}

// With tproxy_port there is no tun: selected traffic is routed to loopback and diverted to the
// core's root_tproxy listener.
type RootTun struct {
	name       string
	index      int
	fd         int
	stopped    bool
	rpFix      bool
	config     *rootTunConfig
	nop        map[int]bool
	routes     map[string]rootRoute
	rules      map[string]rootRule
	chains     [2]*rootChains
	watch      *rootRuleWatch
	repairs    int
	warnedNAT6 bool
}

func NewRootTun(optionsJSON string) (*RootTun, error) {
	config, err := rootParseTunOptions(optionsJSON)
	if err != nil {
		return nil, err
	}
	rootAccess.Lock()
	defer rootAccess.Unlock()
	held := false
	if config.killSwitch {
		if held, err = rootStartHold(config); err != nil {
			return nil, E.Cause(err, "hold traffic")
		}
	}
	if err = rootCleanupLocked(held); err != nil {
		return nil, E.Cause(err, "clean up leftovers")
	}
	rootWarnings = nil
	rootLastName = config.name
	features, err := rootRuleFeaturesLocked()
	if err != nil {
		return nil, err
	}
	if !features.uidRange {
		return nil, E.New("the kernel has no uid range routing rules")
	}
	t := &RootTun{
		name:   config.name,
		fd:     -1,
		nop:    make(map[int]bool),
		routes: make(map[string]rootRoute),
		rules:  make(map[string]rootRule),
		chains: [2]*rootChains{newRootChains(false), newRootChains(true)},
	}
	if config.tproxyPort == 0 {
		err = t.open(config)
	} else {
		err = t.useLoopback()
	}
	if err != nil {
		return nil, err
	}
	if err = t.applyLocked(config); err != nil {
		err = E.Errors(err, rootCleanupLocked(held))
		_ = t.closeFdLocked()
		return nil, err
	}
	if held {
		rootHeld = false
		if err = rootRemoveBand(rootHoldShift); err != nil {
			rootWarnf("end the hold: %v", err)
		}
	}
	rootActive = t
	t.startWatchLocked()
	return t, nil
}

func (t *RootTun) Fd() int32 {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	return int32(t.fd)
}

// ReleaseFd closes the root process's copy once the app holds its own.
func (t *RootTun) ReleaseFd() error {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	return t.closeFdLocked()
}

func (t *RootTun) Name() string {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	return t.name
}

// Update applies new options as a diff; the mode, name, mtu and interface addresses stay as created.
func (t *RootTun) Update(optionsJSON string) error {
	config, err := rootParseTunOptions(optionsJSON)
	if err != nil {
		return err
	}
	rootAccess.Lock()
	defer rootAccess.Unlock()
	if t.stopped {
		return E.New("root tun ", t.name, " is stopped")
	}
	config.name = t.config.name
	config.mtu = t.config.mtu
	config.inet4Address = t.config.inet4Address
	config.inet6Address = t.config.inet6Address
	config.tproxyPort = t.config.tproxyPort
	return t.applyLocked(config)
}

// Stop removes everything unless keepBlock, which leaves rules, tables and chains so captured
// traffic hits the unreachable routes once the app closes the interface.
func (t *RootTun) Stop(keepBlock bool) error {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	if t.stopped {
		return t.closeFdLocked()
	}
	var holdErr error
	if keepBlock {
		holdErr = E.Errors(t.holdLocked()...)
	}
	t.detachLocked()
	if keepBlock {
		rootHeld = true
		return holdErr
	}
	return rootCleanupLocked(false)
}

func (t *RootTun) closeFdLocked() error {
	if t.fd < 0 {
		return nil
	}
	err := unix.Close(t.fd)
	t.fd = -1
	return err
}

func (t *RootTun) detachLocked() {
	t.stopped = true
	_ = t.closeFdLocked()
	if t.watch != nil {
		t.watch.close()
		t.watch = nil
	}
	if rootActive == t {
		rootActive = nil
	}
}

// NewRootTun only succeeds once the rule features are known, so they are cached here.
func (t *RootTun) applyLocked(c *rootTunConfig) error {
	features, _ := rootRuleFeaturesLocked()
	t.passTethered(c)
	var errs []error
	for _, family := range rootFamilies {
		if t.nop[family] {
			continue
		}
		if err := netlink.RuleAdd(rootNopRule(family)); err != nil && !errors.Is(err, unix.EEXIST) {
			errs = append(errs, E.Cause(err, "add rule ", rootRuleNop))
			continue
		}
		t.nop[family] = true
	}
	errs = append(errs, t.applyRoutes(rootDesiredRoutes(c, false))...)
	tproxy := c.tproxyPort != 0
	for i, v6 := range []bool{false, true} {
		chains := t.chains[i]
		errs = append(errs, chains.forward.apply(rootForwardRules(c, t.name, v6))...)
		switch {
		case tproxy:
			// Targets before the rules jumping to them.
			errs = append(errs, chains.divert.apply(rootDivertRules(c, v6))...)
			errs = append(errs, chains.tether.apply(rootTetherRules(c, v6))...)
			errs = append(errs, chains.pre.apply(rootPreRules(c, t.name, v6, false))...)
			errs = append(errs, chains.input.apply(rootInputRules(c, v6))...)
		case t.rpFix && !v6:
			if preErrs := chains.pre.apply(rootPreRules(c, t.name, v6, true)); len(preErrs) > 0 {
				rootWarnf("mark packets from %s for the reverse-path check: %v", t.name, E.Errors(preErrs...))
			}
		}
	}
	var nat4, nat6 [][]string
	if !features.dport {
		nat4 = rootDNSNATRules(c, false, false)
		nat6 = rootDNSNATRules(c, true, false)
	}
	dnsFallback := len(nat4) > 0 && (!tproxy || c.dnsPort == 0)
	errs = append(errs, t.applyRules(rootDesiredRules(c, t.name, features.dport, dnsFallback, t.rpFix, rootLocalNetworkTables()))...)
	errs = append(errs, t.chains[0].dns.apply(nat4)...)
	// Kernels this old often have no IPv6 nat.
	if natErrs := t.chains[1].dns.apply(nat6); len(natErrs) > 0 && !t.warnedNAT6 {
		t.warnedNAT6 = true
		rootWarnf("IPv6 DNS is not redirected to the core: %v", E.Errors(natErrs...))
	}
	t.config = c
	return E.Errors(errs...)
}

// In TPROXY mode loopback outlives the session, so its local routes go explicitly and the unreachables
// take over; tethered traffic is no longer diverted to the missing listener, and redirected DNS goes to a
// privileged port nothing listens on instead of one any app could take over.
func (t *RootTun) holdLocked() []error {
	c := t.config
	features, _ := rootRuleFeaturesLocked()
	errs := t.applyRules(slices.AppendSeq(rootHoldDNSRules(c, features.dport), maps.Values(t.rules)))
	if c.tproxyPort == 0 {
		return errs
	}
	errs = append(errs, t.applyRoutes(rootDesiredRoutes(c, true))...)
	for _, chains := range t.chains {
		errs = append(errs, chains.divert.apply(nil)...)
	}
	if len(t.chains[0].dns.rules) > 0 {
		errs = append(errs, t.chains[0].dns.apply(rootDNSNATRules(c, false, true))...)
	}
	if len(t.chains[1].dns.rules) > 0 {
		_ = t.chains[1].dns.apply(rootDNSNATRules(c, true, true))
	}
	return errs
}

func RootCleanup() error {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	return rootCleanupLocked(false)
}

func rootCleanupLocked(keepHold bool) error {
	if rootActive != nil {
		rootActive.detachLocked()
	}
	rootHeld = keepHold
	var errs []error
	errs = append(errs, rootRemoveChains("nat", rootChainDNS)...)
	errs = append(errs, rootRemoveBand(0))
	if !keepHold {
		errs = append(errs, rootRemoveBand(rootHoldShift), rootDeletePasses())
	}
	errs = append(errs, rootRemoveChains("mangle", rootChainPre, rootChainTether, rootChainDivert)...)
	errs = append(errs, rootRemoveChains("filter", rootChainForward, rootChainInput, rootChainPortLock)...)
	rootCleanupSingTun()
	return E.Errors(errs...)
}

func (t *RootTun) useLoopback() error {
	link, err := netlink.LinkByName("lo")
	if err != nil {
		return E.Cause(err, "find loopback interface")
	}
	t.index = link.Attrs().Index
	return nil
}

func (t *RootTun) open(c *rootTunConfig) error {
	if err := rootWaitInterfaceGone(c.name); err != nil {
		return err
	}
	fd, err := rootOpenTunDevice(c.name)
	if err != nil {
		return err
	}
	t.fd = fd
	if err = t.configureLink(c); err != nil {
		unix.Close(fd)
		t.fd = -1
		return err
	}
	return nil
}

// A previous session's interface lingers until its last fd is closed, so a quick restart waits briefly.
func rootWaitInterfaceGone(name string) error {
	for attempt := 0; ; attempt++ {
		_, err := netlink.LinkByName(name)
		if err != nil {
			var notFound netlink.LinkNotFoundError
			if errors.As(err, &notFound) {
				return nil
			}
			return E.Cause(err, "look up interface ", name)
		}
		if attempt == 10 {
			return E.New("interface ", name, " already exists")
		}
		time.Sleep(100 * time.Millisecond)
	}
}

func rootOpenTunDevice(name string) (int, error) {
	fd, err := unix.Open("/dev/tun", unix.O_RDWR|unix.O_NONBLOCK|unix.O_CLOEXEC, 0)
	if errors.Is(err, unix.ENOENT) {
		fd, err = unix.Open("/dev/net/tun", unix.O_RDWR|unix.O_NONBLOCK|unix.O_CLOEXEC, 0)
	}
	if err != nil {
		return -1, E.Cause(err, "open tun device")
	}
	ifr, err := unix.NewIfreq(name)
	if err != nil {
		unix.Close(fd)
		return -1, E.Cause(err, "interface name ", name)
	}
	ifr.SetUint16(unix.IFF_TUN | unix.IFF_NO_PI | unix.IFF_TUN_EXCL)
	if err = unix.IoctlIfreq(fd, unix.TUNSETIFF, ifr); err != nil {
		unix.Close(fd)
		if errors.Is(err, unix.EBUSY) {
			return -1, E.New("interface ", name, " already exists")
		}
		return -1, E.Cause(err, "create interface ", name)
	}
	return fd, nil
}

func (t *RootTun) configureLink(c *rootTunConfig) error {
	link, err := netlink.LinkByName(c.name)
	if err != nil {
		return E.Cause(err, "find interface ", c.name)
	}
	t.index = link.Attrs().Index
	if err = netlink.LinkSetMTU(link, c.mtu); err != nil {
		return E.Cause(err, "set mtu of ", c.name)
	}
	ipv4Conf := "/proc/sys/net/ipv4/conf/" + c.name + "/"
	ipv6Conf := "/proc/sys/net/ipv6/conf/" + c.name + "/"
	if _, statErr := os.Stat(ipv6Conf); statErr == nil {
		if err = rootWriteSysctl(ipv6Conf+"addr_gen_mode", strconv.Itoa(rootAddrGenModeNone)); err != nil {
			if linkErr := rootSetAddrGenModeNone(t.index); linkErr != nil {
				rootWarnf("keep %s without IPv6 link-local: %v", c.name, linkErr)
			}
		}
	}
	for _, prefix := range slices.Concat(c.inet4Address, c.inet6Address) {
		addr := &netlink.Addr{IPNet: rootIPNet(prefix)}
		if prefix.Addr().Is6() {
			addr.Flags = unix.IFA_F_NODAD
		}
		if err = netlink.AddrAdd(link, addr); err != nil {
			return E.Cause(err, "add address ", prefix, " to ", c.name)
		}
	}
	rpFilter := "2"
	if len(c.inet4Address) == 0 {
		// Without an IPv4 address on the device, rp_filter 1 or 2 drops the replies the core writes
		// back to local apps (no_addr in fib_validate_source), and the effective value is max(all, dev).
		// With src_valid_mark the reverse-path lookup sees the mark packets from the tun get, and
		// rule B+10 resolves it through the DNS table, whose default route is the tun.
		rpFilter = "0"
		if markErr := rootWriteSysctl(ipv4Conf+"src_valid_mark", "1"); markErr == nil {
			t.rpFix = true
		} else if all, readErr := os.ReadFile("/proc/sys/net/ipv4/conf/all/rp_filter"); readErr == nil && strings.TrimSpace(string(all)) != "0" {
			rootWarnf("net.ipv4.conf.all.rp_filter is %s and src_valid_mark failed (%v): replies through the hidden interface get dropped", strings.TrimSpace(string(all)), markErr)
		}
	}
	if err = rootWriteSysctl(ipv4Conf+"rp_filter", rpFilter); err != nil {
		rootWarnf("set rp_filter of %s: %v", c.name, err)
	}
	if len(c.inet6Address) == 0 {
		// netd sets use_oif_addrs_only by default, which leaves a device without addresses no IPv6 source
		// whenever the route carries no src.
		if err = rootWriteSysctl(ipv6Conf+"use_oif_addrs_only", "0"); err != nil && !errors.Is(err, os.ErrNotExist) {
			rootWarnf("set use_oif_addrs_only of %s: %v", c.name, err)
		}
	}
	if err = netlink.LinkSetUp(link); err != nil {
		return E.Cause(err, "bring up ", c.name)
	}
	return nil
}

// The addr_gen_mode sysctl appeared in 4.11; the netlink attribute is older.
func rootSetAddrGenModeNone(index int) error {
	request := nl.NewNetlinkRequest(unix.RTM_SETLINK, unix.NLM_F_ACK)
	message := nl.NewIfInfomsg(unix.AF_UNSPEC)
	message.Index = int32(index)
	request.AddData(message)
	spec := nl.NewRtAttr(unix.IFLA_AF_SPEC, nil)
	spec.AddRtAttr(unix.AF_INET6, nil).AddRtAttr(unix.IFLA_INET6_ADDR_GEN_MODE, []byte{rootAddrGenModeNone})
	request.AddData(spec)
	_, err := request.Execute(unix.NETLINK_ROUTE, 0)
	return err
}

const (
	rootMatchNone = iota
	rootMatchUnspecified
	rootMatchLocal
	rootMatchExact
)

// RootFindConnectionOwner returns the uid owning the socket, or -1 when none matches.
func RootFindConnectionOwner(ipProtocol int32, sourceAddress string, sourcePort int32, destinationAddress string, destinationPort int32) (int32, error) {
	var udp bool
	switch ipProtocol {
	case syscall.IPPROTO_TCP:
	case syscall.IPPROTO_UDP:
		udp = true
	default:
		return -1, E.New("unsupported protocol: ", ipProtocol)
	}
	source, err := rootAddrPort(sourceAddress, sourcePort)
	if err != nil {
		return -1, err
	}
	destination, _ := rootAddrPort(destinationAddress, destinationPort)
	return rootFindSocketOwner(udp, source, destination), nil
}

func rootAddrPort(address string, port int32) (netip.AddrPort, error) {
	addr, err := netip.ParseAddr(address)
	if err != nil {
		return netip.AddrPort{}, E.Cause(err, "parse address ", address)
	}
	if port < 0 || port > math.MaxUint16 {
		return netip.AddrPort{}, E.New("invalid port: ", port)
	}
	return netip.AddrPortFrom(addr.Unmap().WithZone(""), uint16(port)), nil
}

func rootFindSocketOwner(udp bool, source, destination netip.AddrPort) int32 {
	table := "/proc/net/tcp"
	if udp {
		table = "/proc/net/udp"
	}
	if source.Addr().Is6() {
		uid, _ := rootSearchSocketTable(table+"6", source, destination, udp)
		return uid
	}
	uid, score := rootSearchSocketTable(table, source, destination, udp)
	if score == rootMatchExact {
		return uid
	}
	// Java sockets are dual-stack: their IPv4 connections sit v4-mapped in the IPv6 tables.
	mappedUID, mappedScore := rootSearchSocketTable(table+"6", rootMapAddrPort(source), rootMapAddrPort(destination), udp)
	if mappedScore > score {
		return mappedUID
	}
	return uid
}

func rootMapAddrPort(addrPort netip.AddrPort) netip.AddrPort {
	if !addrPort.IsValid() || !addrPort.Addr().Is4() {
		return addrPort
	}
	return netip.AddrPortFrom(netip.AddrFrom16(addrPort.Addr().As16()), addrPort.Port())
}

func rootSearchSocketTable(path string, source, destination netip.AddrPort, udp bool) (int32, int) {
	file, err := os.Open(path)
	if err != nil {
		return -1, rootMatchNone
	}
	defer file.Close()
	localIndex, uidIndex := procNetIndexOfLocal, procNetIndexOfUid
	if localIndex < 0 || uidIndex < 0 {
		localIndex, uidIndex = 1, 7
	}
	inodeIndex := uidIndex + 2
	local := rootProcAddress(source)
	var remote string
	if destination.IsValid() {
		remote = rootProcAddress(destination)
	}
	unspecified := netip.IPv6Unspecified()
	if source.Addr().Is4() {
		unspecified = netip.IPv4Unspecified()
	}
	wildcard := rootProcAddress(netip.AddrPortFrom(unspecified, source.Port()))
	uid, score := int32(-1), rootMatchNone
	scanner := bufio.NewScanner(file)
	scanner.Scan()
	for scanner.Scan() {
		fields := strings.Fields(scanner.Text())
		if len(fields) <= inodeIndex || len(fields) <= localIndex+1 {
			continue
		}
		// TIME_WAIT entries keep neither inode nor owner.
		if fields[inodeIndex] == "0" && fields[uidIndex] == "0" {
			continue
		}
		var rowScore int
		switch {
		case strings.EqualFold(fields[localIndex], local):
			if remote != "" && strings.EqualFold(fields[localIndex+1], remote) {
				rowScore = rootMatchExact
			} else {
				rowScore = rootMatchLocal
			}
		case udp && strings.EqualFold(fields[localIndex], wildcard):
			rowScore = rootMatchUnspecified
		default:
			continue
		}
		if rowScore <= score {
			continue
		}
		rowUID, parseErr := strconv.ParseUint(fields[uidIndex], 10, 32)
		if parseErr != nil {
			continue
		}
		uid, score = int32(rowUID), rowScore
		if score == rootMatchExact {
			break
		}
	}
	return uid, score
}

func rootProcAddress(addrPort netip.AddrPort) string {
	var port [2]byte
	binary.BigEndian.PutUint16(port[:], addrPort.Port())
	return hex.EncodeToString(nativeEndianIP(addrPort.Addr().AsSlice())) + ":" + hex.EncodeToString(port[:])
}
