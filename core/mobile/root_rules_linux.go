package mobile

import (
	"errors"
	"fmt"
	stdlog "log"
	"net"
	"net/netip"
	"slices"
	"strconv"
	"strings"

	"github.com/sagernet/netlink"
	E "github.com/sagernet/sing/common/exceptions"
	"golang.org/x/sys/unix"
)

const (
	rootAndroidLocalNetworkTable = 97
	rootAndroidLocalNetworkMark  = 0x10063
	rootAndroidLocalNetworkMask  = 0x1ffff
	rootAndroidProtectedMark     = 0x20000
	rootAndroidDNSUID            = 1051
	rootAndroidDNSTetherUID      = 1052
)

var (
	rootDNSFallbackPrefix = netip.MustParsePrefix("172.19.0.2/32")
	rootFixedThrow4       = []netip.Prefix{
		netip.MustParsePrefix("127.0.0.0/8"),
		netip.MustParsePrefix("169.254.0.0/16"),
		netip.MustParsePrefix("224.0.0.0/4"),
		netip.MustParsePrefix("255.255.255.255/32"),
	}
	rootFixedThrow6 = []netip.Prefix{
		netip.MustParsePrefix("::1/128"),
		netip.MustParsePrefix("fe80::/10"),
		netip.MustParsePrefix("ff00::/8"),
	}
)

type rootRuleAction uint8

const (
	rootActionSkip rootRuleAction = iota
	rootActionTable
	rootActionCapture
	rootActionDNS
)

// rootRule is the selection (who and what); the action says where it goes, and netlinkRule is
// the only place that turns a capture into "lookup table".
type rootRule struct {
	priority int
	family   int
	iif      string
	dst      netip.Prefix
	uid      rootUIDRange
	uidSet   bool
	proto    uint8
	dport    uint16
	markSet  bool
	mark     uint32
	mask     uint32
	action   rootRuleAction
	table    int
}

func (r rootRule) capture() bool {
	return r.action == rootActionCapture || r.action == rootActionDNS
}

func (r rootRule) lookupTable() int {
	switch r.action {
	case rootActionCapture:
		return rootTableTun
	case rootActionDNS:
		return rootTableDNS
	default:
		return r.table
	}
}

func (r rootRule) String() string {
	var b strings.Builder
	b.WriteString(strconv.Itoa(r.priority))
	if r.family == unix.AF_INET6 {
		b.WriteString(" inet6")
	} else {
		b.WriteString(" inet")
	}
	if r.iif != "" {
		b.WriteString(" iif " + r.iif)
	}
	if r.dst.IsValid() {
		b.WriteString(" to " + r.dst.String())
	}
	if r.uidSet {
		fmt.Fprintf(&b, " uidrange %d-%d", r.uid.Start, r.uid.End)
	}
	if r.proto != 0 {
		fmt.Fprintf(&b, " ipproto %d", r.proto)
	}
	if r.dport != 0 {
		fmt.Fprintf(&b, " dport %d", r.dport)
	}
	if r.markSet {
		fmt.Fprintf(&b, " fwmark %#x/%#x", r.mark, r.mask)
	}
	if r.action == rootActionSkip {
		fmt.Fprintf(&b, " goto %d", rootRuleNop)
	} else {
		fmt.Fprintf(&b, " lookup %d", r.lookupTable())
	}
	return b.String()
}

func (r rootRule) netlinkRule() *netlink.Rule {
	rule := netlink.NewRule()
	rule.Priority = r.priority
	rule.Family = r.family
	rule.IifName = r.iif
	rule.Dst = r.dst
	if r.uidSet {
		rule.UIDRange = netlink.NewRuleUIDRange(r.uid.Start, r.uid.End)
	}
	rule.IPProto = int(r.proto)
	if r.dport != 0 {
		rule.Dport = netlink.NewRulePortRange(r.dport, r.dport)
	}
	if r.markSet {
		rule.Mark = r.mark
		rule.MarkSet = true
		rule.Mask = int(r.mask)
	}
	if r.action == rootActionSkip {
		rule.Goto = rootRuleNop
	} else {
		rule.Table = r.lookupTable()
	}
	return rule
}

// Whether a listed kernel rule is this one, for the watcher's verify.
func (r rootRule) matches(listed netlink.Rule) bool {
	if listed.Priority != r.priority || listed.IifName != r.iif || listed.IPProto != int(r.proto) {
		return false
	}
	if listed.Dst.IsValid() != r.dst.IsValid() || r.dst.IsValid() && listed.Dst != r.dst {
		return false
	}
	if (listed.UIDRange != nil) != r.uidSet || r.uidSet && (listed.UIDRange.Start != r.uid.Start || listed.UIDRange.End != r.uid.End) {
		return false
	}
	if (listed.Dport != nil) != (r.dport != 0) || r.dport != 0 && (listed.Dport.Start != r.dport || listed.Dport.End != r.dport) {
		return false
	}
	if r.markSet {
		if listed.Mark != r.mark || uint32(listed.Mask) != r.mask {
			return false
		}
	} else if listed.Mark != 0 {
		return false
	}
	if r.action == rootActionSkip {
		return listed.Goto == rootRuleNop
	}
	return listed.Table == r.lookupTable()
}

func rootNopRule(family int) *netlink.Rule {
	rule := netlink.NewRule()
	rule.Priority = rootRuleNop
	rule.Family = family
	return rule
}

// TPROXY mode has no tun, so no B+0/B+1.
func rootDesiredRules(c *rootTunConfig, tunName string, dport, dnsFallback, rpFix bool, localTables map[int][]int) []rootRule {
	var rules []rootRule
	for _, family := range rootFamilies {
		add := func(rule rootRule) {
			rule.family = family
			rules = append(rules, rule)
		}
		withUID := func(rule rootRule, uid rootUIDRange) rootRule {
			rule.uid, rule.uidSet = uid, true
			return rule
		}
		withNetID := func(rule rootRule) rootRule {
			if c.netID != 0 {
				rule.markSet, rule.mark, rule.mask = true, c.netID, 0xffff
			}
			return rule
		}
		if tunName != "" {
			for _, table := range localTables[family] {
				add(rootRule{priority: rootRulePriority, iif: tunName, action: rootActionTable, table: table})
			}
			add(rootRule{priority: rootRulePriority + 1, iif: tunName, action: rootActionSkip})
		}
		for _, uid := range c.selfUIDs {
			add(withUID(rootRule{priority: rootRulePriority + 2, action: rootActionSkip}, uid))
		}
		// Resolver sockets are fchown'd to the asking app but carry netd's explicit DNS mark with the
		// protected bit, so DNS is picked up above the exclude and protected-mark skips; the netId
		// match keeps IMS/MMS APN DNS out.
		if dport {
			for _, proto := range []uint8{unix.IPPROTO_UDP, unix.IPPROTO_TCP} {
				dns := rootRule{priority: rootRulePriority + 3, proto: proto, dport: 53, action: rootActionDNS}
				if c.dnsAllApps {
					add(withNetID(dns))
				} else {
					// This rule runs before the exclude skips, so excluded apps are cut out of it here.
					for _, uid := range rootSubtractUIDRanges(c.captureUIDs, c.excludeUIDs) {
						add(withNetID(withUID(dns, uid)))
					}
				}
				if c.tether {
					add(withUID(dns, rootUIDRange{Start: rootAndroidDNSTetherUID, End: rootAndroidDNSTetherUID}))
				}
			}
			if c.netID != 0 && (len(c.captureUIDs) > 0 || c.dnsAllApps) {
				dot := rootRule{priority: rootRulePriority + 4, proto: unix.IPPROTO_TCP, dport: 853, action: rootActionDNS}
				for _, uid := range []uint32{0, rootAndroidDNSUID} {
					add(withNetID(withUID(dot, rootUIDRange{Start: uid, End: uid})))
				}
			}
		} else if dnsFallback && family == unix.AF_INET {
			add(rootRule{priority: rootRulePriority + 3, dst: rootDNSFallbackPrefix, action: rootActionDNS})
		}
		if c.tether {
			for _, name := range c.tetherInterfaces {
				add(rootRule{priority: rootRulePriority + 5, iif: name, action: rootActionCapture})
			}
		}
		for _, uid := range c.excludeUIDs {
			add(withUID(rootRule{priority: rootRulePriority + 6, action: rootActionSkip}, uid))
		}
		add(rootRule{priority: rootRulePriority + 7, markSet: true, mark: rootAndroidProtectedMark, mask: rootAndroidProtectedMark, action: rootActionSkip})
		for _, uid := range c.captureUIDs {
			add(withUID(rootRule{priority: rootRulePriority + 8, iif: "lo", action: rootActionCapture}, uid))
		}
		// The reverse-path lookup runs with iif lo and uid 0. T would throw bypassed sources, such as
		// a LAN resolver whose answers the core writes back, so it goes to D.
		if rpFix && family == unix.AF_INET {
			add(rootRule{priority: rootRulePriority + 10, iif: "lo", markSet: true, mark: rootMarkRPFilter, mask: rootMarkRPFilter, action: rootActionDNS})
		}
	}
	return rules
}

func rootSubtractUIDRanges(ranges, cut []rootUIDRange) []rootUIDRange {
	result := slices.Clone(ranges)
	for _, c := range cut {
		var next []rootUIDRange
		for _, r := range result {
			if c.End < r.Start || c.Start > r.End {
				next = append(next, r)
				continue
			}
			if c.Start > r.Start {
				next = append(next, rootUIDRange{Start: r.Start, End: c.Start - 1})
			}
			if c.End < r.End {
				next = append(next, rootUIDRange{Start: c.End + 1, End: r.End})
			}
		}
		result = next
	}
	return result
}

func (t *RootTun) applyRules(desired []rootRule) []error {
	var errs []error
	want := make(map[string]bool, len(desired))
	for _, rule := range desired {
		want[rule.String()] = true
	}
	add := func(capture bool) {
		for _, rule := range desired {
			key := rule.String()
			if rule.capture() != capture {
				continue
			}
			if _, loaded := t.rules[key]; loaded {
				continue
			}
			if err := netlink.RuleAdd(rule.netlinkRule()); err != nil && !errors.Is(err, unix.EEXIST) {
				errs = append(errs, E.Cause(err, "add rule ", rule))
				continue
			}
			t.rules[key] = rule
		}
	}
	remove := func(capture bool) {
		for key, rule := range t.rules {
			if rule.capture() != capture || want[key] {
				continue
			}
			if err := netlink.RuleDel(rule.netlinkRule()); err != nil && !rootIsNotFound(err) {
				errs = append(errs, E.Cause(err, "delete rule ", rule))
				continue
			}
			delete(t.rules, key)
		}
	}
	// New skips land before stale captures leave, stale skips leave last: nothing that should skip
	// the core is captured halfway through an update.
	add(false)
	remove(true)
	add(true)
	remove(false)
	return errs
}

// The new session's own rules and tables without a way out. False means nothing was blocked before.
func rootStartHold(c *rootTunConfig) (bool, error) {
	var kept, older bool
	for _, family := range rootFamilies {
		listed, err := netlink.RuleList(family)
		if err != nil {
			return false, E.Cause(err, "list rules")
		}
		for _, rule := range listed {
			if rule.Priority >= rootRulePriority && rule.Priority <= rootRuleNop+rootHoldShift {
				kept = true
				older = older || rule.Priority > rootRuleNop
			}
		}
	}
	if !kept {
		return false, nil
	}
	features, err := rootRuleFeaturesLocked()
	if err != nil || !features.uidRange {
		return false, err
	}
	if older {
		// An earlier failed start's hold has the exceptions of its own settings; this copy covers while it is replaced.
		if err = rootPutHold(c, features.dport, 0); err != nil {
			return true, err
		}
	}
	if err = rootRemoveBand(rootHoldShift); err != nil {
		return true, err
	}
	return true, rootPutHold(c, features.dport, rootHoldShift)
}

func rootPutHold(c *rootTunConfig, dport bool, shift int) error {
	for _, route := range rootDesiredRoutes(c, true) {
		route.table += shift
		if err := netlink.RouteReplace(route.netlinkRoute(0, false)); err != nil {
			return E.Cause(err, "add route ", route)
		}
	}
	desired := append(rootDesiredRules(c, "", dport, false, false, nil), rootHoldDNSRules(c, dport)...)
	rules := []*netlink.Rule{rootNopRule(unix.AF_INET), rootNopRule(unix.AF_INET6)}
	for _, rule := range desired {
		rules = append(rules, rule.netlinkRule())
	}
	for _, rule := range rules {
		rule.Priority += shift
		if rule.Goto >= 0 {
			rule.Goto += shift
		}
		if rule.Table >= 0 {
			rule.Table += shift
		}
		if err := netlink.RuleAdd(rule); err != nil && !errors.Is(err, unix.EEXIST) {
			return E.Cause(err, "add rule ", rule.Priority)
		}
	}
	return nil
}

// Nothing updates a hold, so these rules do not go by the default network as the session's do.
// Without port rules, DNS is told by the uid and the mark of the resolver's sockets.
func rootHoldDNSRules(c *rootTunConfig, dport bool) []rootRule {
	uids := rootSubtractUIDRanges(c.captureUIDs, c.excludeUIDs)
	if c.tether {
		uids = append(uids, rootUIDRange{Start: rootAndroidDNSTetherUID, End: rootAndroidDNSTetherUID})
	}
	var rules []rootRule
	add := func(rule rootRule, uid rootUIDRange) {
		rule.iif, rule.uid, rule.uidSet, rule.action = "lo", uid, true, rootActionDNS
		for _, family := range rootFamilies {
			rule.family = family
			rules = append(rules, rule)
		}
	}
	for _, uid := range uids {
		if dport {
			add(rootRule{priority: rootRulePriority + 3, proto: unix.IPPROTO_UDP, dport: 53}, uid)
			add(rootRule{priority: rootRulePriority + 3, proto: unix.IPPROTO_TCP, dport: 53}, uid)
		} else {
			add(rootRule{priority: rootRulePriority + 3, markSet: true, mark: rootAndroidProtectedMark, mask: rootAndroidProtectedMark}, uid)
		}
	}
	if len(c.captureUIDs) > 0 {
		// The resolver's own uid sends encrypted DNS, up to Android 10 every app's plain DNS too; there DNS over TLS comes as root.
		add(rootRule{priority: rootRulePriority + 4}, rootUIDRange{Start: rootAndroidDNSUID, End: rootAndroidDNSUID})
		if dport {
			add(rootRule{priority: rootRulePriority + 4, markSet: true, mark: rootAndroidProtectedMark, mask: rootAndroidProtectedMark, proto: unix.IPPROTO_TCP, dport: 853}, rootUIDRange{})
		}
	}
	return rules
}

// The session's rules and tables, or with rootHoldShift those of the hold.
func rootRemoveBand(shift int) error {
	var errs []error
	for _, family := range rootFamilies {
		errs = append(errs, rootDeleteBandRules(family, shift))
	}
	for _, family := range rootFamilies {
		for _, table := range []int{rootTableTun, rootTableDNS} {
			errs = append(errs, rootFlushTable(family, table+shift))
		}
	}
	return E.Errors(errs...)
}

func rootDeleteBandRules(family, shift int) error {
	rules, err := netlink.RuleList(family)
	if err != nil {
		return E.Cause(err, "list rules")
	}
	var priorities []int
	nops := 0
	for _, rule := range rules {
		switch {
		case rule.Priority == rootRuleNop+shift:
			nops++
		case rule.Priority >= rootRulePriority+shift && rule.Priority < rootRuleNop+shift:
			priorities = append(priorities, rule.Priority)
		}
	}
	// Highest priority number first and the goto target last, so no capture outlives the skips
	// evaluated before it.
	slices.Sort(priorities)
	slices.Reverse(priorities)
	for range nops {
		priorities = append(priorities, rootRuleNop+shift)
	}
	var errs []error
	for _, priority := range priorities {
		errs = append(errs, rootDeleteRuleAt(family, priority))
	}
	return E.Errors(errs...)
}

func rootDeleteRuleAt(family, priority int) error {
	rule := netlink.NewRule()
	rule.Family = family
	rule.Priority = priority
	if err := netlink.RuleDel(rule); err != nil && !rootIsNotFound(err) {
		return E.Cause(err, "delete rule ", priority)
	}
	return nil
}

type rootRuleSupport struct {
	checked  bool
	uidRange bool
	dport    bool
}

var rootRuleFeatures rootRuleSupport

// Kernels silently drop fib rule attributes they do not know (uid ranges before 4.10 outside
// Android backports, ipproto/dport before 4.17), so support is read back from a test rule.
func rootRuleFeaturesLocked() (rootRuleSupport, error) {
	if rootRuleFeatures.checked {
		return rootRuleFeatures, nil
	}
	uidRange, uidErr := rootProbeRuleAttribute(rootRuleNop-2, func(rule *netlink.Rule) {
		rule.UIDRange = netlink.NewRuleUIDRange(0, 0)
	}, func(rule netlink.Rule) bool {
		return rule.UIDRange != nil
	})
	dport, dportErr := rootProbeRuleAttribute(rootRuleNop-1, func(rule *netlink.Rule) {
		rule.IPProto = unix.IPPROTO_UDP
		rule.Dport = netlink.NewRulePortRange(53, 53)
	}, func(rule netlink.Rule) bool {
		return rule.IPProto == unix.IPPROTO_UDP && rule.Dport != nil
	})
	definitive := func(err error) bool {
		return err == nil || errors.Is(err, unix.EINVAL) || errors.Is(err, unix.EOPNOTSUPP)
	}
	features := rootRuleSupport{uidRange: uidRange, dport: dport}
	var errs []error
	for _, err := range []error{uidErr, dportErr} {
		if !definitive(err) {
			errs = append(errs, err)
		}
	}
	if len(errs) > 0 {
		return features, E.Cause(E.Errors(errs...), "probe routing rules")
	}
	if !dport {
		stdlog.Println("root: no ipproto/dport fib rules, IPv4 DNS goes through iptables nat, IPv6 DNS is not captured")
	}
	features.checked = true
	rootRuleFeatures = features
	return features, nil
}

func rootProbeRuleAttribute(priority int, set func(*netlink.Rule), check func(netlink.Rule) bool) (bool, error) {
	rule := netlink.NewRule()
	rule.Family = unix.AF_INET
	rule.Priority = priority
	set(rule)
	if err := netlink.RuleAdd(rule); err != nil && !errors.Is(err, unix.EEXIST) {
		return false, err
	}
	defer rootDeleteRuleAt(unix.AF_INET, priority)
	rules, err := netlink.RuleListFiltered(unix.AF_INET, &netlink.Rule{Priority: priority}, netlink.RT_FILTER_PRIORITY)
	if err != nil {
		return false, err
	}
	for _, listed := range rules {
		if check(listed) {
			return true, nil
		}
	}
	return false, nil
}

// Newer netd gives tethering downstreams their own local tables, all selected by the local
// network's explicit mark; table 97 is always included.
func rootLocalNetworkTables() map[int][]int {
	tables := make(map[int][]int, len(rootFamilies))
	for _, family := range rootFamilies {
		list := []int{rootAndroidLocalNetworkTable}
		rules, err := netlink.RuleList(family)
		if err == nil {
			for _, rule := range rules {
				if rule.Mark != rootAndroidLocalNetworkMark || rule.Mask != rootAndroidLocalNetworkMask || rule.UIDRange != nil {
					continue
				}
				switch rule.Table {
				case unix.RT_TABLE_UNSPEC, unix.RT_TABLE_DEFAULT, unix.RT_TABLE_MAIN, unix.RT_TABLE_LOCAL, rootTableTun, rootTableDNS:
					continue
				}
				if rule.Table > 0 && !slices.Contains(list, rule.Table) {
					list = append(list, rule.Table)
				}
			}
		}
		tables[family] = list
	}
	return tables
}

type rootRoute struct {
	family int
	table  int
	kind   uint8
	dst    netip.Prefix
	src    netip.Addr
}

func (r rootRoute) String() string {
	kind := "dev"
	switch r.kind {
	case unix.RTN_LOCAL:
		kind = "local"
	case unix.RTN_THROW:
		kind = "throw"
	case unix.RTN_UNREACHABLE:
		kind = "unreachable"
	}
	return fmt.Sprintf("table %d %s %s", r.table, kind, r.dst)
}

func (r rootRoute) netlinkRoute(index int, withSrc bool) *netlink.Route {
	route := &netlink.Route{Table: r.table, Dst: rootIPNet(r.dst), Type: int(r.kind)}
	switch r.kind {
	case unix.RTN_UNICAST:
		route.LinkIndex = index
		route.Scope = netlink.SCOPE_LINK
		if withSrc && r.src.IsValid() {
			route.Src = &net.IPNet{IP: r.src.AsSlice()}
		}
	case unix.RTN_LOCAL:
		route.LinkIndex = index
		route.Scope = netlink.SCOPE_HOST
		if withSrc && r.src.IsValid() {
			route.Src = &net.IPNet{IP: r.src.AsSlice()}
		}
	case unix.RTN_UNREACHABLE:
		route.Priority = rootUnreachableMetric
	}
	return route
}

// TPROXY mode routes to loopback instead of the tun. A local route without a preferred source makes
// the source the destination itself, so loopback addresses are given; hold drops those routes.
func rootDesiredRoutes(c *rootTunConfig, hold bool) []rootRoute {
	kind, src4, src6 := uint8(unix.RTN_UNICAST), c.src4, c.src6
	if c.tproxyPort != 0 {
		kind, src4, src6 = unix.RTN_LOCAL, netip.AddrFrom4([4]byte{127, 0, 0, 1}), netip.IPv6Loopback()
	}
	if len(c.inet4Address) > 0 {
		src4 = c.inet4Address[0].Addr()
	}
	if len(c.inet6Address) > 0 {
		src6 = c.inet6Address[0].Addr()
	}
	default4 := netip.PrefixFrom(netip.IPv4Unspecified(), 0)
	default6 := netip.PrefixFrom(netip.IPv6Unspecified(), 0)
	var routes []rootRoute
	for _, table := range []int{rootTableTun, rootTableDNS} {
		if !hold {
			routes = append(routes, rootRoute{family: unix.AF_INET, table: table, kind: kind, dst: default4, src: src4})
			// DNS over IPv6 is captured even without IPv6 routing: IPv6-only networks (464XLAT) have only IPv6 resolvers.
			if c.ipv6 || table == rootTableDNS {
				routes = append(routes, rootRoute{family: unix.AF_INET6, table: table, kind: kind, dst: default6, src: src6})
			}
		}
		routes = append(routes,
			rootRoute{family: unix.AF_INET, table: table, kind: unix.RTN_UNREACHABLE, dst: default4},
			rootRoute{family: unix.AF_INET6, table: table, kind: unix.RTN_UNREACHABLE, dst: default6},
		)
	}
	throws := func(family int, fixed, bypass []netip.Prefix) {
		seen := make(map[netip.Prefix]bool)
		for _, prefix := range slices.Concat(fixed, bypass) {
			if prefix.Bits() == 0 || seen[prefix] {
				continue
			}
			seen[prefix] = true
			routes = append(routes, rootRoute{family: family, table: rootTableTun, kind: unix.RTN_THROW, dst: prefix})
		}
	}
	throws(unix.AF_INET, rootFixedThrow4, c.bypass4)
	throws(unix.AF_INET6, rootFixedThrow6, c.bypass6)
	return routes
}

func (t *RootTun) applyRoutes(desired []rootRoute) []error {
	var errs []error
	want := make(map[string]bool, len(desired))
	for _, route := range desired {
		key := route.String()
		want[key] = true
		if route.kind == unix.RTN_UNICAST || route.kind == unix.RTN_LOCAL {
			if err := t.replaceTunRoute(route); err != nil {
				errs = append(errs, err)
				continue
			}
		} else if _, loaded := t.routes[key]; !loaded {
			if err := netlink.RouteReplace(route.netlinkRoute(t.index, false)); err != nil {
				errs = append(errs, E.Cause(err, "add route ", route))
				continue
			}
		}
		t.routes[key] = route
	}
	for key, route := range t.routes {
		if want[key] {
			continue
		}
		deletable := route.netlinkRoute(t.index, false)
		deletable.Scope = netlink.SCOPE_NOWHERE
		if err := netlink.RouteDel(deletable); err != nil && !rootIsNotFound(err) {
			errs = append(errs, E.Cause(err, "delete route ", route))
			continue
		}
		delete(t.routes, key)
	}
	return errs
}

// Replaced on every apply: the kernel drops a route whose src address goes away, which happens
// whenever the default network changes.
func (t *RootTun) replaceTunRoute(route rootRoute) error {
	err := netlink.RouteReplace(route.netlinkRoute(t.index, true))
	if err == nil {
		return nil
	}
	if !route.src.IsValid() || route.kind == unix.RTN_LOCAL {
		return E.Cause(err, "add route ", route)
	}
	if fallbackErr := netlink.RouteReplace(route.netlinkRoute(t.index, false)); fallbackErr != nil {
		return E.Cause(err, "add route ", route, " src ", route.src)
	}
	rootWarnf("%s: src %s rejected (%v), routed without src", route, route.src, err)
	return nil
}

func rootFlushTable(family, table int) error {
	var errs []error
	for range 3 {
		routes, err := netlink.RouteListFiltered(family, &netlink.Route{Table: table}, netlink.RT_FILTER_TABLE)
		if err != nil {
			return E.Cause(err, "list table ", table)
		}
		if len(routes) == 0 {
			return nil
		}
		errs = errs[:0]
		for _, route := range routes {
			if err = netlink.RouteDel(rootDeletableRoute(route, family)); err != nil && !rootIsNotFound(err) {
				errs = append(errs, E.Cause(err, "flush table ", table))
			}
		}
	}
	return E.Errors(errs...)
}

func rootDeletableRoute(route netlink.Route, family int) *netlink.Route {
	deletable := &netlink.Route{
		Table:    route.Table,
		Dst:      route.Dst,
		Type:     route.Type,
		Priority: route.Priority,
		Scope:    netlink.SCOPE_NOWHERE,
	}
	if deletable.Dst == nil {
		if family == unix.AF_INET6 {
			deletable.Dst = &net.IPNet{IP: net.IPv6zero, Mask: net.CIDRMask(0, 128)}
		} else {
			deletable.Dst = &net.IPNet{IP: net.IPv4zero.To4(), Mask: net.CIDRMask(0, 32)}
		}
	}
	if route.Type == unix.RTN_UNICAST {
		deletable.LinkIndex = route.LinkIndex
	}
	return deletable
}
