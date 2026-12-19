package mobile

import (
	"context"
	"encoding/json"
	"fmt"
	"math"
	"net"
	"net/netip"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"time"

	E "github.com/sagernet/sing/common/exceptions"
)

const (
	rootChainForward  = "throne_fwd"
	rootChainPortLock = "throne_portlock"
	rootChainDNS      = "throne_dns"
	rootChainPre      = "throne_pre"
	rootChainTether   = "throne_tether"
	rootChainDivert   = "throne_divert"
	rootChainInput    = "throne_in"
	rootExecTimeout   = 15 * time.Second
	// Unprivileged apps cannot bind it, and nothing listens there.
	rootClosedPort = 9
)

func rootFindBinary(name string) string {
	for _, dir := range []string{"/system/bin/", "/system/xbin/", "/sbin/", "/usr/sbin/", "/usr/bin/", "/bin/"} {
		if info, err := os.Stat(dir + name); err == nil && !info.IsDir() {
			return dir + name
		}
	}
	if path, err := exec.LookPath(name); err == nil {
		return path
	}
	return ""
}

func rootExec(binary string, args ...string) (string, error) {
	ctx, cancel := context.WithTimeout(context.Background(), rootExecTimeout)
	defer cancel()
	output, err := exec.CommandContext(ctx, binary, args...).CombinedOutput()
	if err != nil {
		return string(output), E.Cause(err, filepath.Base(binary), " ", strings.Join(args, " "), " [", strings.TrimSpace(string(output)), "]")
	}
	return string(output), nil
}

func rootIPTablesName(v6 bool) string {
	if v6 {
		return "ip6tables"
	}
	return "iptables"
}

type rootIPTables struct {
	path string
}

func rootIPTablesFor(v6 bool) *rootIPTables {
	path := rootFindBinary(rootIPTablesName(v6))
	if path == "" {
		return nil
	}
	return &rootIPTables{path: path}
}

func (i *rootIPTables) run(args ...string) (string, error) {
	return rootExec(i.path, append([]string{"-w"}, args...)...)
}

// Creates the chain, or empties a leftover one.
func (i *rootIPTables) ensureChain(table, chain string) error {
	_, err := i.run("-t", table, "-N", chain)
	if err == nil {
		return nil
	}
	if _, flushErr := i.run("-t", table, "-F", chain); flushErr != nil {
		return err
	}
	return nil
}

func (i *rootIPTables) ensureJump(table, hook string, rule ...string) error {
	if _, err := i.run(slices.Concat([]string{"-t", table, "-C", hook}, rule)...); err == nil {
		return nil
	}
	_, err := i.run(slices.Concat([]string{"-t", table, "-I", hook, "1"}, rule)...)
	return err
}

func (i *rootIPTables) removeChains(table string, chains ...string) error {
	return i.removeOwnedChains(table, func(chain string) bool {
		return slices.Contains(chains, chain)
	})
}

// Removes the chains and every rule jumping to them, flushing all before deleting any since they
// may jump to each other; a table the binary cannot list (no IPv6 nat on some kernels) holds
// nothing of ours.
func (i *rootIPTables) removeOwnedChains(table string, owns func(chain string) bool) error {
	output, err := i.run("-t", table, "-S")
	if err != nil {
		return nil
	}
	var (
		errs       []error
		existing   []string
		references [][]string
	)
	for _, line := range strings.Split(output, "\n") {
		fields := strings.Fields(line)
		if len(fields) < 2 {
			continue
		}
		switch fields[0] {
		case "-N":
			if owns(fields[1]) {
				existing = append(existing, fields[1])
			}
		case "-A":
			if owns(fields[1]) {
				continue
			}
			for index := 2; index < len(fields)-1; index++ {
				if fields[index] == "-j" && owns(fields[index+1]) {
					references = append(references, fields[1:])
					break
				}
			}
		}
	}
	for _, reference := range references {
		if _, err = i.run(slices.Concat([]string{"-t", table, "-D"}, reference)...); err != nil {
			errs = append(errs, err)
		}
	}
	for _, op := range []string{"-F", "-X"} {
		for _, chain := range existing {
			if _, err = i.run("-t", table, op, chain); err != nil {
				errs = append(errs, err)
			}
		}
	}
	return E.Errors(errs...)
}

func rootRemoveChains(table string, chains ...string) []error {
	var errs []error
	for _, v6 := range []bool{false, true} {
		if ipt := rootIPTablesFor(v6); ipt != nil {
			errs = append(errs, ipt.removeChains(table, chains...))
		}
	}
	return errs
}

// An empty hook makes a chain only other chains jump to.
type rootChainState struct {
	v6      bool
	table   string
	chain   string
	hook    string
	jump    []string
	head    func(rule []string) bool
	created bool
	jumped  bool
	rules   map[string][]string
}

func newRootChainState(v6 bool, table, chain, hook string, jump []string, head func(rule []string) bool) *rootChainState {
	return &rootChainState{
		v6:    v6,
		table: table,
		chain: chain,
		hook:  hook,
		jump:  jump,
		head:  head,
		rules: make(map[string][]string),
	}
}

func rootIsReturnRule(rule []string) bool {
	return len(rule) > 0 && rule[len(rule)-1] == "RETURN"
}

// The chain and its jump are created on first use, then only the rule diff is applied.
func (s *rootChainState) apply(desired [][]string) []error {
	if len(desired) == 0 && len(s.rules) == 0 {
		return nil
	}
	ipt := rootIPTablesFor(s.v6)
	if ipt == nil {
		return []error{E.New(rootIPTablesName(s.v6), " not found")}
	}
	if !s.created {
		if err := ipt.ensureChain(s.table, s.chain); err != nil {
			return []error{err}
		}
		s.created = true
	}
	var errs []error
	want := make(map[string]bool, len(desired))
	for _, rule := range desired {
		key := strings.Join(rule, " ")
		want[key] = true
		if _, loaded := s.rules[key]; loaded {
			continue
		}
		op := []string{"-t", s.table, "-A", s.chain}
		if s.head != nil && s.head(rule) {
			op = []string{"-t", s.table, "-I", s.chain, "1"}
		}
		if _, err := ipt.run(slices.Concat(op, rule)...); err != nil {
			errs = append(errs, err)
			continue
		}
		s.rules[key] = rule
	}
	for key, rule := range s.rules {
		if want[key] {
			continue
		}
		if _, err := ipt.run(slices.Concat([]string{"-t", s.table, "-D", s.chain}, rule)...); err != nil {
			if _, checkErr := ipt.run(slices.Concat([]string{"-t", s.table, "-C", s.chain}, rule)...); checkErr == nil {
				errs = append(errs, err)
				continue
			}
		}
		delete(s.rules, key)
	}
	if !s.jumped && s.hook != "" {
		if err := ipt.ensureJump(s.table, s.hook, slices.Concat(s.jump, []string{"-j", s.chain})...); err != nil {
			errs = append(errs, err)
		} else {
			s.jumped = true
		}
	}
	return errs
}

type rootChains struct {
	forward *rootChainState
	dns     *rootChainState
	pre     *rootChainState
	tether  *rootChainState
	divert  *rootChainState
	input   *rootChainState
}

func newRootChains(v6 bool) *rootChains {
	return &rootChains{
		forward: newRootChainState(v6, "filter", rootChainForward, "FORWARD", nil, nil),
		dns:     newRootChainState(v6, "nat", rootChainDNS, "OUTPUT", nil, rootIsReturnRule),
		pre:     newRootChainState(v6, "mangle", rootChainPre, "PREROUTING", nil, nil),
		tether:  newRootChainState(v6, "mangle", rootChainTether, "", nil, rootIsReturnRule),
		divert:  newRootChainState(v6, "mangle", rootChainDivert, "", nil, nil),
		input:   newRootChainState(v6, "filter", rootChainInput, "INPUT", nil, nil),
	}
}

// netd rewrites its parent chains when it restarts, dropping our jumps from INPUT and FORWARD.
func (c *rootChains) forgetJumps() {
	for _, state := range []*rootChainState{c.forward, c.dns, c.pre, c.tether, c.divert, c.input} {
		state.jumped = false
	}
}

func rootMarkArg(mark uint32) string {
	return fmt.Sprintf("%#x/%#x", mark, mark)
}

func rootLoopbackAddr(v6 bool) string {
	if v6 {
		return "::1"
	}
	return "127.0.0.1"
}

// TPROXY mode. Remote unicast arriving on lo was routed there by T or D; tethered traffic first
// leaves out what T throws.
func rootPreRules(c *rootTunConfig, tunName string, v6, rpFix bool) [][]string {
	if c.tproxyPort == 0 {
		if rpFix && !v6 {
			return [][]string{{"-i", tunName, "-j", "MARK", "--set-xmark", rootMarkArg(rootMarkRPFilter)}}
		}
		return nil
	}
	rules := [][]string{rootCapturedOnLo(v6, "-j", rootChainDivert)}
	if rootTethersFamily(c, v6) {
		for _, name := range c.tetherInterfaces {
			rules = append(rules, []string{"-i", name, "-j", rootChainTether})
		}
	}
	return rules
}

// rootCapturedOnLo matches what T or D looped back. IPv4 addrtype reads the local table, so UNICAST
// excludes local, broadcast and multicast; IPv6 UNICAST includes the phone's own addresses, hence
// ! LOCAL. GKI kernels have no addrtype: there T and D's preferred source gives it away, a loopback
// source with a destination that is not loopback, which local traffic never has. A captured
// socket bound to another source is then left undiverted and fails.
func rootCapturedOnLo(v6 bool, target ...string) []string {
	var match []string
	switch {
	case !rootHasMatch(v6, "addrtype"):
		loopback := "127.0.0.0/8"
		if v6 {
			loopback = "::1/128"
		}
		match = []string{"-i", "lo", "-s", rootLoopbackAddr(v6), "!", "-d", loopback}
	case v6:
		match = []string{"-i", "lo", "-m", "addrtype", "!", "--dst-type", "LOCAL"}
	default:
		match = []string{"-i", "lo", "-m", "addrtype", "--dst-type", "UNICAST"}
	}
	return slices.Concat(match, target)
}

// Without IPv6 in the core, tethered IPv6 hits T's unreachable route undiverted.
func rootTethersFamily(c *rootTunConfig, v6 bool) bool {
	return c.tether && len(c.tetherInterfaces) > 0 && (!v6 || c.ipv6)
}

// Tethered traffic for the phone itself. Without addrtype that is what is not link unicast and
// the tether interfaces' own prefixes as they are now; the rest of the phone's addresses are
// diverted, which only costs a hop through the core.
func rootTetherLocal(c *rootTunConfig, v6 bool) [][]string {
	switch {
	case rootHasMatch(v6, "addrtype") && v6:
		return [][]string{{"-m", "addrtype", "--dst-type", "LOCAL", "-j", "RETURN"}}
	case rootHasMatch(v6, "addrtype"):
		return [][]string{{"-m", "addrtype", "!", "--dst-type", "UNICAST", "-j", "RETURN"}}
	}
	var rules [][]string
	if rootHasMatch(v6, "pkttype") {
		rules = append(rules, []string{"-m", "pkttype", "!", "--pkt-type", "unicast", "-j", "RETURN"})
	}
	for _, name := range c.tetherInterfaces {
		iface, err := net.InterfaceByName(name)
		if err != nil {
			continue
		}
		addresses, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, address := range addresses {
			ipNet, ok := address.(*net.IPNet)
			if !ok {
				continue
			}
			addr, ok := netip.AddrFromSlice(ipNet.IP)
			if !ok || addr.Unmap().Is4() == v6 {
				continue
			}
			bits, _ := ipNet.Mask.Size()
			rules = append(rules, []string{"-d", netip.PrefixFrom(addr.Unmap(), bits).Masked().String(), "-j", "RETURN"})
		}
	}
	return rules
}

// Without addrtype, throne_in cannot tell tethered traffic for remote hosts from the phone's own,
// so what is neither TCP nor UDP leaves throne_tether marked for it.
func rootTetherRules(c *rootTunConfig, v6 bool) [][]string {
	if !rootTethersFamily(c, v6) {
		return nil
	}
	rules := rootTetherLocal(c, v6)
	fixed, bypass := rootFixedThrow4, c.bypass4
	if v6 {
		fixed, bypass = rootFixedThrow6, c.bypass6
	}
	seen := make(map[netip.Prefix]bool)
	for _, prefix := range slices.Concat(fixed, bypass) {
		if prefix.Bits() == 0 || seen[prefix] {
			continue
		}
		seen[prefix] = true
		rules = append(rules, []string{"-d", prefix.String(), "-j", "RETURN"})
	}
	rules = append(rules, []string{"-j", rootChainDivert})
	if !rootHasMatch(v6, "addrtype") {
		rules = append(rules, []string{"-j", "MARK", "--set-xmark", rootMarkArg(rootMarkTProxy)})
	}
	return rules
}

// TPROXY ends the traversal, so only TCP and UDP are diverted; the rest is stopped in throne_in.
func rootDivertRules(c *rootTunConfig, v6 bool) [][]string {
	port := strconv.Itoa(int(c.tproxyPort))
	var rules [][]string
	for _, proto := range []string{"tcp", "udp"} {
		rules = append(rules, []string{"-p", proto, "-j", "TPROXY", "--on-port", port, "--on-ip", rootLoopbackAddr(v6), "--tproxy-mark", rootMarkArg(rootMarkTProxy)})
	}
	return rules
}

// Only T and D route remote unicast to loopback, so what reaches INPUT that way and is neither TCP
// nor UDP (ICMP above all) came from a captured app or tethered client; IPv6 would even answer
// pings for any address. The listener's port is closed to direct connections: what TPROXY
// delivers keeps its remote destination and carries the mark, and a direct one would make the
// core dial itself. The chain is diffed by appending, so every rule here keeps its place.
func rootInputRules(c *rootTunConfig, v6 bool) [][]string {
	port := strconv.Itoa(int(c.tproxyPort))
	diverted := rootMarkArg(rootMarkTProxy)
	rules := [][]string{
		{"-p", "tcp", "--dport", port, "-m", "mark", "!", "--mark", diverted, "-j", "REJECT", "--reject-with", "tcp-reset"},
		{"-p", "udp", "--dport", port, "-m", "mark", "!", "--mark", diverted, "-j", "REJECT"},
		{"-p", "tcp", "-j", "RETURN"},
		{"-p", "udp", "-j", "RETURN"},
	}
	if rootHasMatch(v6, "conntrack") {
		rules = append(rules, []string{"-m", "conntrack", "--ctstate", "RELATED", "-j", "RETURN"})
	}
	if !rootHasMatch(v6, "addrtype") {
		return append(rules,
			rootCapturedOnLo(v6, "-j", "REJECT"),
			[]string{"-m", "mark", "--mark", diverted, "-j", "REJECT"},
		)
	}
	if v6 {
		rules = append(rules, []string{"-m", "addrtype", "--dst-type", "LOCAL", "-j", "RETURN"})
		for _, prefix := range rootFixedThrow6 {
			rules = append(rules, []string{"-d", prefix.String(), "-j", "RETURN"})
		}
	} else {
		rules = append(rules, []string{"-m", "addrtype", "!", "--dst-type", "UNICAST", "-j", "RETURN"})
	}
	rules = append(rules, []string{"-i", "lo", "-j", "REJECT"})
	if rootTethersFamily(c, v6) {
		for _, name := range c.tetherInterfaces {
			rules = append(rules, []string{"-i", name, "-j", "REJECT"})
		}
	}
	return rules
}

// netd's tetherctrl_FORWARD ends in DROP and knows nothing about the tun.
func rootForwardRules(c *rootTunConfig, tunName string, v6 bool) [][]string {
	if !c.tether || c.tproxyPort != 0 {
		return nil
	}
	var rules [][]string
	for _, name := range c.tetherInterfaces {
		if v6 && !c.ipv6 {
			rules = append(rules, []string{"-i", name, "-j", "REJECT"})
			continue
		}
		rules = append(rules,
			[]string{"-i", name, "-o", tunName, "-j", "ACCEPT"},
			[]string{"-i", tunName, "-o", name, "-j", "ACCEPT"},
		)
	}
	return rules
}

// DNS capture for kernels without ipproto/dport fib rules. The tun mode DNATs IPv4 to the tun's DNS
// address, which a rule at the DNS priority routes into the DNS table. TPROXY mode DNATs both
// families to dns-in when its port is known, for every app: resolver sockets belong to netd as far
// as the owner match goes, the asking app's uid is only in sk_uid.
func rootDNSNATRules(c *rootTunConfig, v6, hold bool) [][]string {
	target := rootDNSFallbackPrefix.Addr().String()
	switch {
	case c.tproxyPort != 0 && c.dnsPort != 0:
		port := int(c.dnsPort)
		if hold {
			port = rootClosedPort
		}
		target = netip.AddrPortFrom(netip.MustParseAddr(rootLoopbackAddr(v6)), uint16(port)).String()
	case v6:
		return nil
	}
	var rules [][]string
	for _, uid := range c.selfUIDs {
		rules = append(rules, []string{"-m", "owner", "--uid-owner", uid.String(), "-j", "RETURN"})
	}
	var mark []string
	if c.netID != 0 {
		mark = []string{"-m", "mark", "--mark", fmt.Sprintf("%#x/0xffff", c.netID)}
	}
	add := func(owner []string, withMark bool) {
		for _, proto := range []string{"udp", "tcp"} {
			rule := []string{"-p", proto, "--dport", "53"}
			if withMark {
				rule = append(rule, mark...)
			}
			rule = append(rule, owner...)
			rules = append(rules, append(rule, "-j", "DNAT", "--to-destination", target))
		}
	}
	switch {
	case c.dnsAllApps || c.tproxyPort != 0 && len(c.captureUIDs) > 0:
		add(nil, true)
	case c.tproxyPort == 0:
		for _, uid := range c.captureUIDs {
			add([]string{"-m", "owner", "--uid-owner", uid.String()}, true)
		}
	}
	if c.tether {
		add([]string{"-m", "owner", "--uid-owner", strconv.Itoa(rootAndroidDNSTetherUID)}, false)
	}
	if len(rules) == len(c.selfUIDs) {
		return nil
	}
	return rules
}

type rootPortLockOptions struct {
	TCPPorts  []int32        `json:"tcp_ports"`
	UDPPorts  []int32        `json:"udp_ports"`
	AllowUIDs []rootUIDRange `json:"allow_uids"`
}

func rootPorts(ports []int32) ([]int, error) {
	var result []int
	for _, port := range ports {
		if port <= 0 || port > math.MaxUint16 {
			return nil, E.New("invalid port: ", port)
		}
		if !slices.Contains(result, int(port)) {
			result = append(result, int(port))
		}
	}
	slices.Sort(result)
	return result, nil
}

// RootSetPortLock rejects loopback connections to the given ports except from allow_uids; empty
// port lists remove the lock.
func RootSetPortLock(optionsJSON string) error {
	var options rootPortLockOptions
	if strings.TrimSpace(optionsJSON) != "" {
		if err := json.Unmarshal([]byte(optionsJSON), &options); err != nil {
			return E.Cause(err, "parse port lock options")
		}
	}
	tcpPorts, err := rootPorts(options.TCPPorts)
	if err != nil {
		return err
	}
	udpPorts, err := rootPorts(options.UDPPorts)
	if err != nil {
		return err
	}
	allow, err := rootNormalizeUIDRanges(options.AllowUIDs)
	if err != nil {
		return err
	}
	rootAccess.Lock()
	defer rootAccess.Unlock()
	var errs []error
	for _, v6 := range []bool{false, true} {
		rules := rootPortLockRules(v6, tcpPorts, udpPorts, allow)
		ipt := rootIPTablesFor(v6)
		switch {
		case ipt == nil:
			if len(rules) > 0 {
				errs = append(errs, E.New(rootIPTablesName(v6), " not found"))
			}
		case len(rules) == 0:
			errs = append(errs, ipt.removeChains("filter", rootChainPortLock))
		default:
			errs = append(errs, rootFillPortLock(ipt, rules))
		}
	}
	const noConntrack = "no conntrack match: DNS redirected to dns-in is not exempt from the port lock"
	if (len(tcpPorts) > 0 || len(udpPorts) > 0) && !rootHasMatch(false, "conntrack") && !slices.Contains(rootWarnings, noConntrack) {
		rootWarnf(noConntrack)
	}
	return E.Errors(errs...)
}

// TPROXY mode loops app traffic to remote hosts through lo as well, so only local destinations are
// locked. The DNAT exemption lets through what Throne's own nat rules redirect to its ports.
func rootPortLockRules(v6 bool, tcpPorts, udpPorts []int, allow []rootUIDRange) [][]string {
	if len(tcpPorts) == 0 && len(udpPorts) == 0 {
		return nil
	}
	var rules [][]string
	switch {
	case rootHasMatch(v6, "addrtype"):
		rules = append(rules, []string{"-m", "addrtype", "!", "--dst-type", "LOCAL", "-j", "RETURN"})
	case v6:
		rules = append(rules, []string{"!", "-d", "::1/128", "-j", "RETURN"})
	default:
		rules = append(rules, []string{"!", "-d", "127.0.0.0/8", "-j", "RETURN"})
	}
	if rootHasMatch(v6, "conntrack") {
		rules = append(rules, []string{"-m", "conntrack", "--ctstate", "DNAT", "-j", "RETURN"})
	}
	for _, uid := range allow {
		rules = append(rules, []string{"-m", "owner", "--uid-owner", uid.String(), "-j", "RETURN"})
	}
	for _, port := range tcpPorts {
		rules = append(rules, []string{"-p", "tcp", "--dport", strconv.Itoa(port), "-j", "REJECT", "--reject-with", "tcp-reset"})
	}
	for _, port := range udpPorts {
		rules = append(rules, []string{"-p", "udp", "--dport", strconv.Itoa(port), "-j", "REJECT"})
	}
	return rules
}

func rootFillPortLock(ipt *rootIPTables, rules [][]string) error {
	if err := ipt.ensureChain("filter", rootChainPortLock); err != nil {
		return err
	}
	for _, rule := range rules {
		if _, err := ipt.run(slices.Concat([]string{"-t", "filter", "-A", rootChainPortLock}, rule)...); err != nil {
			return err
		}
	}
	return ipt.ensureJump("filter", "OUTPUT", "-o", "lo", "-j", rootChainPortLock)
}
