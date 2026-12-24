package guard

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"log"
	"net"
	"net/netip"
	"os"
	"os/exec"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"ThroneCore/internal/pfctl"
)

const pfTamperedMessage = "pf was disabled or the kill switch rules were removed by another program"

type pfBackend struct {
	cfg      *config
	events   chan<- Event
	id       string
	anchor   string
	lock     *os.File
	token    string
	tokenPID string
	loaded   bool

	tuns          []string
	allowIfaces   []string
	reloadFailing bool

	stop     chan struct{}
	stopOnce sync.Once
	workers  sync.WaitGroup
}

func newBackend() (backend, error) {
	if os.Geteuid() != 0 {
		return nil, newError(CodePrivilege, "the kill switch needs the core to have root privileges")
	}
	return &pfBackend{}, nil
}

func parseRouteGetInterface(out string) string {
	for line := range strings.Lines(out) {
		if _, value, ok := strings.Cut(line, "interface:"); ok {
			return strings.TrimSpace(value)
		}
	}
	return ""
}

func defaultRouteInterfacesDarwin() map[string]bool {
	ifaces := make(map[string]bool)
	for _, args := range [][]string{
		{"-n", "get", "default"},
		{"-n", "get", "-inet6", "default"},
	} {
		out, err := exec.Command("/sbin/route", args...).Output()
		if err != nil {
			continue
		}
		if iface := parseRouteGetInterface(string(out)); iface != "" {
			ifaces[iface] = true
		}
	}
	return ifaces
}

func (b *pfBackend) Arm(cfg *config, events chan<- Event) error {
	b.cfg = cfg
	b.events = events
	if err := b.arm(); err != nil {
		b.teardown()
		return err
	}
	var absent []string
	for _, name := range cfg.AllowInterfaces {
		if name == "lo0" || slices.Contains(b.allowIfaces, name) {
			continue
		}
		absent = append(absent, name)
	}
	if len(absent) > 0 {
		select {
		case events <- Event{Message: "the kill switch cannot find the allow interfaces " + strings.Join(absent, "; ") + "; pf matches them by name once their adapter appears"}:
		default:
		}
	}
	if len(b.allowIfaces) > 0 {
		defaults := defaultRouteInterfacesDarwin()
		if len(defaults) > 0 {
			var carrying []string
			for _, iface := range b.allowIfaces {
				if defaults[iface] {
					carrying = append(carrying, iface)
				}
			}
			if len(carrying) > 0 {
				select {
				case events <- Event{Message: "the allow interfaces " + strings.Join(carrying, "; ") + " carry a default route; listing them lets all traffic leave through that uplink"}:
				default:
				}
			}
		}
	}
	b.stop = make(chan struct{})
	b.workers.Add(2)
	goSafe(events, func() {
		defer b.workers.Done()
		watchInterfaces(b.stop, 5*time.Second, b.recheck)
	})
	goSafe(events, func() {
		defer b.workers.Done()
		b.watchdog()
	})
	return nil
}

func (b *pfBackend) arm() error {
	var raw [4]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return newError(CodeInternal, "generate the anchor id: %w", err)
	}
	b.id = hex.EncodeToString(raw[:])
	b.anchor = pfAnchorPrefix + b.id

	lock, err := os.OpenFile(pfLockPath(b.id), os.O_RDWR|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return newError(CodeInternal, "create the kill switch lock: %w", err)
	}
	b.lock = lock
	// The kernel drops a flock even on SIGKILL: CleanupStale reads a free lock as a dead guard.
	if err = syscall.Flock(int(lock.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		return newError(CodeInternal, "lock %s: %w", lock.Name(), err)
	}

	b.token, b.tokenPID, err = pfctl.Enable()
	if err != nil {
		return newError(CodeInternal, "enable pf: %w", err)
	}
	if _, err = fmt.Fprintf(lock, "%s %s\n", b.token, b.tokenPID); err != nil {
		return newError(CodeInternal, "record the pf token: %w", err)
	}

	b.tuns, _ = findTuns(b.cfg.TunPrefixes)
	b.allowIfaces, _ = findAllowedInterfaces(b.cfg.AllowInterfaces, b.tuns)
	b.loaded = true
	if err = b.load(b.tuns, b.allowIfaces); err != nil {
		return newError(CodeInternal, "load the kill switch rules: %w", err)
	}
	if err = checkMainRuleset(); err != nil {
		return err
	}
	// pf states bypass rule evaluation; a replacing guard keeps them (the API pass's and Throne's flows) only if its predecessor
	// never stopped blocking. A flush also ends Throne's live TCP flows, since S/SA never picks a connection up mid-stream.
	if !b.cfg.KeepStates || !liveGuardAnchor(b.id) {
		if _, err = pfctl.Run(nil, "-F", "states"); err != nil {
			return newError(CodeInternal, "flush the pf states: %w", err)
		}
	}
	cleanupStale(b.id)
	log.Printf("guard: pf anchor %s armed, tun %v, allow interfaces %v", b.anchor, b.tuns, b.allowIfaces)
	return nil
}

func (b *pfBackend) Disarm() {
	b.stopOnce.Do(func() {
		if b.stop != nil {
			close(b.stop)
		}
	})
	b.workers.Wait()
	b.teardown()
}

func (b *pfBackend) teardown() {
	if b.lock == nil {
		return
	}
	if b.loaded {
		err := pfctl.FlushAnchor(b.anchor)
		if err != nil {
			err = pfctl.FlushAnchor(b.anchor)
		}
		if err != nil {
			log.Printf("guard: %v", err)
		}
		b.loaded = false
	}
	if b.token != "" {
		if err := pfctl.ReleaseToken(b.token, b.tokenPID); err != nil {
			log.Printf("guard: release the pf reference: %v", err)
		}
		b.token = ""
	}
	if err := os.Remove(b.lock.Name()); err != nil {
		log.Printf("guard: %v", err)
	}
	_ = b.lock.Close()
	b.lock = nil
}

func (b *pfBackend) load(tuns []string, allowIfaces []string) error {
	_, err := pfctl.Run([]byte(pfRuleset(b.cfg, tuns, allowIfaces)), "-o", "none", "-a", b.anchor, "-f", "-")
	return err
}

// recheck runs on the interface watcher only, which therefore owns tuns, allowIfaces and reloadFailing.
func (b *pfBackend) recheck() {
	tuns, err := findTuns(b.cfg.TunPrefixes)
	if err != nil {
		return
	}
	allowIfaces, err := findAllowedInterfaces(b.cfg.AllowInterfaces, tuns)
	if err != nil {
		return
	}
	if slices.Equal(tuns, b.tuns) && slices.Equal(allowIfaces, b.allowIfaces) {
		return
	}
	if err = b.load(tuns, allowIfaces); err != nil {
		log.Printf("guard: reload pf rules for tun %v and allow interfaces %v: %v", tuns, allowIfaces, err)
		if !b.reloadFailing {
			b.reloadFailing = true
			select {
			case b.events <- Event{Message: "the kill switch could not follow the tun and allow interfaces: " + err.Error()}:
			default:
			}
		}
		return
	}
	b.reloadFailing = false
	b.tuns, b.allowIfaces = tuns, allowIfaces
	log.Printf("guard: tun %v, allow interfaces %v", tuns, allowIfaces)
}

func (b *pfBackend) watchdog() {
	ticker := time.NewTicker(5 * time.Second)
	defer ticker.Stop()
	retried := false
	for {
		select {
		case <-b.stop:
			return
		case <-ticker.C:
		}
		err := b.verify()
		if err == nil {
			retried = false
			continue
		}
		if errors.Is(err, pfctl.ErrIncomplete) && !retried {
			retried = true
			log.Printf("guard: pf check did not finish, retrying: %v", err)
			continue
		}
		log.Printf("guard: pf check failed: %v", err)
		select {
		case b.events <- Event{Fatal: true, Code: CodeTampered, Message: pfTamperedMessage}:
		case <-b.stop:
		}
		return
	}
}

func (b *pfBackend) verify() error {
	info, err := pfctl.Run(nil, "-s", "info")
	if err != nil {
		return err
	}
	if !strings.Contains(info.Stdout, "Status: Enabled") {
		return errors.New("pf is disabled")
	}
	rules, err := pfctl.Run(nil, "-a", b.anchor, "-s", "rules")
	if err != nil {
		return err
	}
	if strings.TrimSpace(rules.Stdout) == "" {
		return fmt.Errorf("pf anchor %s is empty", b.anchor)
	}
	return checkMainRuleset()
}

func checkMainRuleset() error {
	rules, err := pfctl.Run(nil, "-s", "rules")
	if err != nil {
		return newError(CodeInternal, "read the pf main ruleset: %w", err)
	}
	for line := range strings.Lines(rules.Stdout) {
		if strings.HasPrefix(strings.TrimSpace(line), `anchor "`+pfctl.RootAnchor+`/*"`) {
			return nil
		}
	}
	return newError(CodeUnsupported, "the pf main ruleset (/etc/pf.conf) does not evaluate com.apple anchors")
}

// cfg.BridgeName is ignored: the bridge's forwarded packets carry no pf tag yet, so they stay blocked.
func pfRuleset(cfg *config, tuns []string, allowIfaces []string) string {
	var rules strings.Builder
	add := func(format string, args ...any) {
		_, _ = fmt.Fprintf(&rules, format+"\n", args...)
	}
	add("pass out quick on lo0 all no state")
	// Ahead of the LAN DNS block: the tun's own DNS address may fall inside a LAN prefix.
	for _, tun := range tuns {
		add("pass out quick on %s all no state", tun)
	}
	// Allow interfaces and CIDRs permit traffic that must escape the kill switch (Tailscale, corporate VPN,
	// external admin SSH); they sit above the LAN rules and never carry a group clause.
	for _, iface := range allowIfaces {
		add("pass out quick on %s all no state", iface)
	}
	allow4, allow6 := splitPrefixes(cfg.AllowPrefixes)
	if len(allow4) > 0 {
		add("pass out quick inet from any to { %s } no state", pfHosts(allow4))
	}
	if len(allow6) > 0 {
		add("pass out quick inet6 from any to { %s } no state", pfHosts(allow6))
	}
	add("pass out quick inet proto udp from any port 68 to any port 67 no state")
	add("pass out quick inet6 proto udp from any port 546 to any port 547 no state")
	add("pass out quick inet6 proto 58 all icmp6-type { 130 131 132 133 134 135 136 137 143 } no state")
	add("pass out quick inet proto 2 from any to 224.0.0.0/4 no state")
	// A group match looks the socket up under pf's global lock, against XNU's pcb lock order (#2217): states confine it
	// to a flow's first packet, S/SA, checked before the group, keeps it off every other TCP packet, and every rule
	// that passes without one sits ahead of the group rules.
	// pf ignores group on non-TCP/UDP packets and on fragments: proto and a port clause keep both off these rules.
	if cfg.AllowLAN {
		var ports []string
		for _, port := range lanDNSPorts {
			ports = append(ports, strconv.Itoa(int(port)))
		}
		dnsPorts := strings.Join(ports, " ")
		for _, lan := range []struct{ af, hosts string }{{"inet", pfHosts(lanPrefixes4)}, {"inet6", pfHosts(lanPrefixes6)}} {
			add("pass out quick %s proto tcp from any to { %s } port { %s } group %d flags S/SA keep state", lan.af, lan.hosts, dnsPorts, GID)
			add("pass out quick %s proto udp from any to { %s } port { %s } group %d keep state", lan.af, lan.hosts, dnsPorts, GID)
			add("block drop out quick %s proto { tcp udp } from any to { %s } port { %s }", lan.af, lan.hosts, dnsPorts)
			add("pass out quick %s from any to { %s } no state", lan.af, lan.hosts)
		}
	}
	add("pass out quick proto tcp from any to any port 0:65535 group %d flags S/SA keep state", GID)
	add("pass out quick proto udp from any to any port 0:65535 group %d keep state", GID)
	if cfg.APIPort != 0 {
		// The state an inbound connection creates carries the API's replies past the final block.
		add("pass in quick proto tcp from any to any port %d keep state", cfg.APIPort)
	}
	add("block drop out quick all")
	return rules.String()
}

func pfHosts(prefixes []netip.Prefix) string {
	hosts := make([]string, 0, len(prefixes))
	for _, prefix := range prefixes {
		hosts = append(hosts, prefix.String())
	}
	return strings.Join(hosts, " ")
}

// Only a utun carrying one of the tun's exact addresses counts: a LAN may share the tun's subnet.
func findTuns(prefixes []netip.Prefix) ([]string, error) {
	if len(prefixes) == 0 {
		return nil, nil
	}
	interfaces, err := net.Interfaces()
	if err != nil {
		return nil, err
	}
	var names []string
	for _, iface := range interfaces {
		if !strings.HasPrefix(iface.Name, "utun") || !interfaceNamePattern.MatchString(iface.Name) {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			return nil, err
		}
		if carriesAny(addrs, prefixes) {
			names = append(names, iface.Name)
		}
	}
	slices.Sort(names)
	return names, nil
}

// findAllowedInterfaces keeps the configured allow_interfaces names that exist right now, excluding lo0 and the tun
// interfaces; a missing transient utun or wg interface must not fail anchor loading.
func findAllowedInterfaces(configured []string, tuns []string) ([]string, error) {
	if len(configured) == 0 {
		return nil, nil
	}
	interfaces, err := net.Interfaces()
	if err != nil {
		return nil, err
	}
	existing := make(map[string]bool, len(interfaces))
	for _, iface := range interfaces {
		existing[iface.Name] = true
	}
	isTun := make(map[string]bool, len(tuns))
	for _, tun := range tuns {
		isTun[tun] = true
	}
	var found []string
	seen := make(map[string]bool)
	for _, name := range configured {
		if name == "lo0" || !existing[name] || isTun[name] || seen[name] {
			continue
		}
		seen[name] = true
		found = append(found, name)
	}
	slices.Sort(found)
	return found, nil
}

func carriesAny(addrs []net.Addr, prefixes []netip.Prefix) bool {
	for _, addr := range addrs {
		ipNet, ok := addr.(*net.IPNet)
		if !ok {
			continue
		}
		ip, ok := netip.AddrFromSlice(ipNet.IP)
		if !ok {
			continue
		}
		for _, prefix := range prefixes {
			if ip.Unmap() == prefix.Addr().Unmap() {
				return true
			}
		}
	}
	return false
}
