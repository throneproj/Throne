package mobile

import (
	stdlog "log"
	"slices"
	"strconv"
	"strings"

	"github.com/sagernet/netlink"
	tun "github.com/sagernet/sing-tun"
	E "github.com/sagernet/sing/common/exceptions"
	"golang.org/x/sys/unix"
)

// What sing-tun's Android auto-redirect leaves behind when the helper dies under it, removed the way
// its own stale-state cleanup does (redirect_iptables.go, redirect_route_linux.go,
// redirect_route_vpnservice_android.go, redirect_route_bypass_android.go). Its BPF map edits are
// keyed to the VPN interface and go with that network.

const (
	singTunTableName            = "sing-box"
	singTunRedirectRulePriority = 1
	singTunReservedMarkMask     = 0xE31FFFFF
)

var (
	singTunChainSuffixes = []string{
		"forward", "input", "output", "output-loopback", "output-mark", "output-prematch",
		"output-protect", "output-tproxy", "postrouting", "prerouting", "prerouting-local",
		"prerouting-loopback", "prerouting-mark", "prerouting-prematch", "prerouting-tproxy",
		"reset", "unreachable-forward", "unreachable-output",
	}
	singTunBranchPrefixes = []string{"cont", "include", "local", "redirect"}
)

func singTunOwnsChain(name string) bool {
	suffix, found := strings.CutPrefix(name, singTunTableName+"-")
	if !found {
		return false
	}
	if slices.Contains(singTunChainSuffixes, suffix) {
		return true
	}
	prefix, counter, found := strings.Cut(suffix, "-")
	if !found || !slices.Contains(singTunBranchPrefixes, prefix) {
		return false
	}
	_, err := strconv.ParseUint(counter, 10, 32)
	return err == nil
}

// configureMarks on Android: the lowest free bit outside the input, output and reset marks.
func singTunTProxyMark(marks uint32) uint32 {
	for bit := uint32(1); bit != 0; bit <<= 1 {
		if (singTunReservedMarkMask|marks)&bit == 0 {
			return bit
		}
	}
	return 0
}

// Skipped while a session in this process owns the state. Errors are logged only: a failure here
// must not keep a kill switch hold from ending.
func rootCleanupSingTun() {
	if autoRedirectSessions.Load() > 0 {
		return
	}
	var errs []error
	for _, v6 := range []bool{false, true} {
		if ipt := rootIPTablesFor(v6); ipt != nil {
			for _, table := range []string{"nat", "mangle", "filter"} {
				errs = append(errs, ipt.removeOwnedChains(table, singTunOwnsChain))
			}
		}
	}
	inputMark := uint32(tun.DefaultAutoRedirectInputMarkAndroid)
	outputMark := uint32(tun.DefaultAutoRedirectOutputMarkAndroid)
	resetMark := uint32(tun.DefaultAutoRedirectResetMarkAndroid)
	singTunDeleteStaleRules(singTunRedirectRulePriority, 0)
	singTunDeleteStaleRules(singTunRedirectRulePriority, singTunTProxyMark(inputMark|outputMark|resetMark))
	priority := tun.DefaultIPRoute2RuleIndex
	for _, family := range rootFamilies {
		rules, err := netlink.RuleList(family)
		if err != nil {
			continue
		}
		for index := range rules {
			rule := &rules[index]
			if rule.Priority != priority && rule.Priority != priority+1 {
				continue
			}
			if rule.Mark != inputMark && rule.Mark != outputMark && rule.Mark != resetMark {
				continue
			}
			rule.MarkSet = true
			_ = netlink.RuleDel(rule)
		}
	}
	for offset := range 3 {
		singTunDeleteStaleRules(priority+offset, 0)
	}
	if err := E.Errors(errs...); err != nil {
		stdlog.Println("root: clean up sing-tun leftovers:", err)
	}
}

func singTunDeleteStaleRules(priority int, mark uint32) {
	for _, family := range rootFamilies {
		rules, err := netlink.RuleListFiltered(family, &netlink.Rule{Priority: priority}, netlink.RT_FILTER_PRIORITY)
		if err != nil {
			continue
		}
		for index := range rules {
			rule := &rules[index]
			if rule.Mark != mark || rule.Table <= 255 {
				continue
			}
			singTunFlushTable(rule.Table)
			rule.MarkSet = rule.Mark != 0
			_ = netlink.RuleDel(rule)
		}
	}
}

func singTunFlushTable(table int) {
	for _, family := range []int{unix.AF_INET, unix.AF_INET6} {
		routes, _ := netlink.RouteListFiltered(family, &netlink.Route{Table: table}, netlink.RT_FILTER_TABLE)
		for index := range routes {
			_ = netlink.RouteDel(rootDeletableRoute(routes[index], family))
		}
	}
}
