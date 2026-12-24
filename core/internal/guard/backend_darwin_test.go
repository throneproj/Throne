//go:build darwin

package guard

import (
	"net/netip"
	"strconv"
	"strings"
	"testing"
)

func TestPFRulesetCoexistence(t *testing.T) {
	cfg := &config{
		AllowLAN: true,
		AllowPrefixes: []netip.Prefix{
			netip.MustParsePrefix("100.64.0.0/10"),
			netip.MustParsePrefix("fd7a:115c:a1e0::/48"),
		},
	}
	rules := pfRuleset(cfg, nil, []string{"tailscale0"})
	lines := strings.Split(rules, "\n")
	indexOf := func(substr string) int {
		for i, line := range lines {
			if strings.Contains(line, substr) {
				return i
			}
		}
		return -1
	}
	dnsBlock := -1
	for i, line := range lines {
		if strings.HasPrefix(line, "block drop out quick") && strings.Contains(line, "53 853") {
			dnsBlock = i
		}
	}
	if dnsBlock < 0 {
		t.Fatal("the LAN DNS block rules are missing")
	}
	ifaceIndex := indexOf("pass out quick on tailscale0 all no state")
	cidr4Index := indexOf("pass out quick inet from any to { 100.64.0.0/10 } no state")
	cidr6Index := indexOf("pass out quick inet6 from any to { fd7a:115c:a1e0::/48 } no state")
	if ifaceIndex < 0 || cidr4Index < 0 || cidr6Index < 0 {
		t.Fatalf("the allow rules are missing: iface %d, cidr4 %d, cidr6 %d", ifaceIndex, cidr4Index, cidr6Index)
	}
	if ifaceIndex > dnsBlock || cidr4Index > dnsBlock || cidr6Index > dnsBlock {
		t.Error("the allow rules must precede the LAN DNS block rules")
	}
	for _, line := range lines {
		if strings.Contains(line, "tailscale0") && strings.Contains(line, "group") {
			t.Errorf("an allow rule carries a group clause: %s", line)
		}
	}
	if indexOf("group "+strconv.Itoa(GID)) < 0 {
		t.Error("the GID group rules are missing")
	}
}

func TestPFRulesetAllowWithoutAllowLAN(t *testing.T) {
	cfg := &config{
		AllowPrefixes: []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10")},
	}
	rules := pfRuleset(cfg, nil, []string{"tailscale0"})
	if !strings.Contains(rules, "pass out quick on tailscale0 all no state") {
		t.Error("the tailscale0 allow rule is missing")
	}
	if !strings.Contains(rules, "pass out quick inet from any to { 100.64.0.0/10 } no state") {
		t.Error("the 100.64.0.0/10 allow rule is missing")
	}
	if !strings.Contains(rules, "block drop out quick all") {
		t.Error("the final block rule is missing")
	}
	for _, line := range strings.Split(rules, "\n") {
		if strings.Contains(line, "tailscale0") && strings.Contains(line, "group") {
			t.Errorf("the allow rule carries a group clause: %s", line)
		}
	}
}

func TestParseRouteGetInterface(t *testing.T) {
	out := "   route to: default\ndestination: default\n       mask: default\n    gateway: 192.168.1.1\n  interface: en0\n      flags: <UP,GATEWAY,DONE,STATIC,PRCLONING,GLOBAL>\n"
	if got := parseRouteGetInterface(out); got != "en0" {
		t.Fatalf("parseRouteGetInterface = %q, want en0", got)
	}
	if got := parseRouteGetInterface("   route to: default\n"); got != "" {
		t.Fatalf("parseRouteGetInterface without an interface line = %q, want empty", got)
	}
}
