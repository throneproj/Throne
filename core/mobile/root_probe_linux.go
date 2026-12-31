package mobile

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"

	"golang.org/x/sys/unix"
)

type rootProbeResult struct {
	UID          int    `json:"uid"`
	Kernel       string `json:"kernel"`
	RuleDport    bool   `json:"rule_dport"`
	SELinux      string `json:"selinux"`
	IPTables     string `json:"iptables"`
	IP6Tables    string `json:"ip6tables"`
	TunDevice    bool   `json:"tun_device"`
	TProxy       bool   `json:"tproxy"`
	AddrType     bool   `json:"addrtype"`
	Conntrack    bool   `json:"conntrack"`
	TTL          bool   `json:"ttl"`
	HL           bool   `json:"hl"`
	OwnerMatch   bool   `json:"owner_match"`
	MACMatch     bool   `json:"mac_match"`
	RootSolution string `json:"root_solution"`
}

func RootProbe() string {
	result := rootProbeResult{
		UID:          os.Getuid(),
		Kernel:       rootKernelRelease(),
		SELinux:      rootSELinuxMode(),
		IPTables:     rootFindBinary("iptables"),
		IP6Tables:    rootFindBinary("ip6tables"),
		TunDevice:    rootPathExists("/dev/tun") || rootPathExists("/dev/net/tun"),
		RootSolution: rootSolution(),
	}
	targets := rootProcNames("/proc/net/ip_tables_targets")
	targets6 := rootProcNames("/proc/net/ip6_tables_targets")
	matches := rootProcNames("/proc/net/ip_tables_matches")
	// GKI kernels have no addrtype; the TPROXY rules then fall back to matching source and mark.
	result.AddrType = matches["addrtype"]
	result.TProxy = targets["TPROXY"] && matches["mark"] && result.IPTables != ""
	if rootPathExists("/proc/net/if_inet6") {
		result.TProxy = result.TProxy && targets6["TPROXY"] && rootHasMatch(true, "mark") && result.IP6Tables != ""
	}
	result.Conntrack = matches["conntrack"]
	result.TTL = targets["TTL"]
	result.HL = targets6["HL"]
	result.OwnerMatch = matches["owner"]
	result.MACMatch = matches["mac"]
	if result.UID == 0 {
		rootAccess.Lock()
		features, _ := rootRuleFeaturesLocked()
		rootAccess.Unlock()
		result.RuleDport = features.dport
	}
	content, err := json.Marshal(result)
	if err != nil {
		return "{}"
	}
	return string(content)
}

func rootKernelRelease() string {
	var uts unix.Utsname
	if err := unix.Uname(&uts); err != nil {
		return ""
	}
	return unix.ByteSliceToString(uts.Release[:])
}

func rootSELinuxMode() string {
	content, err := os.ReadFile("/sys/fs/selinux/enforce")
	switch {
	case errors.Is(err, os.ErrNotExist):
		return "disabled"
	case err != nil:
		return ""
	case strings.TrimSpace(string(content)) == "1":
		return "enforcing"
	default:
		return "permissive"
	}
}

func rootPathExists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
}

// The listing only holds built-in or loaded netfilter extensions.
func rootProcNames(path string) map[string]bool {
	names := make(map[string]bool)
	content, err := os.ReadFile(path)
	if err != nil {
		return names
	}
	for _, line := range strings.Split(string(content), "\n") {
		if name := strings.TrimSpace(line); name != "" {
			names[name] = true
		}
	}
	return names
}

func rootHasMatch(v6 bool, name string) bool {
	if v6 {
		return rootProcNames("/proc/net/ip6_tables_matches")[name]
	}
	return rootProcNames("/proc/net/ip_tables_matches")[name]
}

func rootSolution() string {
	// KernelSU and APatch first: switching from Magisk tends to leave /data/adb/magisk behind.
	for _, candidate := range []struct{ path, name string }{
		{"/data/adb/ksu", "kernelsu"},
		{"/data/adb/ap", "apatch"},
		{"/data/adb/magisk", "magisk"},
	} {
		if rootPathExists(candidate.path) {
			return candidate.name
		}
	}
	return ""
}

func RootDumpState() string {
	rootAccess.Lock()
	name := rootLastName
	features := rootRuleFeatures
	warnings := slices.Clone(rootWarnings)
	status := "no active interface"
	switch {
	case rootActive != nil && rootActive.config.tproxyPort != 0:
		status = fmt.Sprintf("active tproxy port %d, dns port %d, kill switch %t", rootActive.config.tproxyPort, rootActive.config.dnsPort, rootActive.config.killSwitch)
	case rootActive != nil:
		status = fmt.Sprintf("active %s, fd released %t, kill switch %t, rp_filter fix %t", rootActive.name, rootActive.fd < 0, rootActive.config.killSwitch, rootActive.rpFix)
	case rootHeld:
		status = "held by the kill switch"
	}
	if rootActive != nil {
		status += fmt.Sprintf(", rule watch %t, rules restored %d times", rootActive.watch != nil, rootActive.repairs)
	}
	var tethered []string
	if rootActive != nil {
		tethered = rootActive.config.tethered()
	}
	autoRedirects := autoRedirectSessions.Load()
	rootAccess.Unlock()

	var b strings.Builder
	b.WriteString("== root ==\n" + status + "\n")
	if autoRedirects > 0 {
		fmt.Fprintf(&b, "auto-redirect sessions %d\n", autoRedirects)
	}
	if features.checked {
		fmt.Fprintf(&b, "uid range rules %t, ipproto/dport rules %t\n", features.uidRange, features.dport)
	}
	for _, warning := range warnings {
		b.WriteString("warning: " + warning + "\n")
	}
	if ip := rootFindBinary("ip"); ip != "" {
		rootDumpCommand(&b, ip, "rule", "show")
		rootDumpCommand(&b, ip, "-6", "rule", "show")
		for _, table := range []int{rootTableTun, rootTableDNS, rootTableTun + rootHoldShift, rootTableDNS + rootHoldShift} {
			rootDumpCommand(&b, ip, "route", "show", "table", strconv.Itoa(table))
			rootDumpCommand(&b, ip, "-6", "route", "show", "table", strconv.Itoa(table))
		}
		if name != "" {
			rootDumpCommand(&b, ip, "addr", "show", "dev", name)
		}
	}
	if tc := rootFindBinary("tc"); tc != "" {
		for _, tether := range tethered {
			rootDumpCommand(&b, tc, "filter", "show", "dev", tether, "ingress")
		}
	}
	for _, v6 := range []bool{false, true} {
		ipt := rootIPTablesFor(v6)
		if ipt == nil {
			continue
		}
		for _, chain := range [][2]string{
			{"filter", rootChainForward}, {"filter", rootChainInput}, {"filter", rootChainPortLock}, {"nat", rootChainDNS},
			{"mangle", rootChainPre}, {"mangle", rootChainTether}, {"mangle", rootChainDivert},
		} {
			if output, err := ipt.run("-t", chain[0], "-S", chain[1]); err == nil {
				fmt.Fprintf(&b, "== %s -t %s -S %s ==\n%s", rootIPTablesName(v6), chain[0], chain[1], rootWithNewline(output))
			}
		}
	}
	paths := []string{
		"/proc/sys/net/ipv4/ip_forward",
		"/proc/sys/net/ipv4/conf/all/rp_filter",
		"/proc/sys/net/ipv4/conf/all/src_valid_mark",
		"/proc/sys/net/ipv4/conf/lo/route_localnet",
		"/proc/sys/net/ipv4/tcp_fwmark_accept",
		"/proc/sys/net/ipv4/fwmark_reflect",
		"/proc/sys/net/ipv6/fwmark_reflect",
		"/proc/sys/net/ipv6/conf/all/forwarding",
	}
	if name != "" {
		paths = append(paths,
			"/proc/sys/net/ipv4/conf/"+name+"/rp_filter",
			"/proc/sys/net/ipv4/conf/"+name+"/src_valid_mark",
			"/proc/sys/net/ipv6/conf/"+name+"/addr_gen_mode",
			"/proc/sys/net/ipv6/conf/"+name+"/disable_ipv6",
			"/proc/sys/net/ipv6/conf/"+name+"/use_oif_addrs_only",
		)
	}
	var sysctls strings.Builder
	for _, path := range paths {
		if content, err := os.ReadFile(path); err == nil {
			fmt.Fprintf(&sysctls, "%s = %s\n", strings.TrimPrefix(path, "/proc/sys/"), strings.TrimSpace(string(content)))
		}
	}
	if sysctls.Len() > 0 {
		b.WriteString("== sysctl ==\n" + sysctls.String())
	}
	return b.String()
}

func rootDumpCommand(b *strings.Builder, binary string, args ...string) {
	output, err := rootExec(binary, args...)
	if err != nil {
		return
	}
	fmt.Fprintf(b, "== %s %s ==\n%s", filepath.Base(binary), strings.Join(args, " "), rootWithNewline(output))
}

func rootWithNewline(content string) string {
	if content == "" || strings.HasSuffix(content, "\n") {
		return content
	}
	return content + "\n"
}
