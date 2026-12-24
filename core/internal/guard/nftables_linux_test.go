//go:build linux

package guard

import (
	"net/netip"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/sagernet/nftables"
	"github.com/sagernet/nftables/expr"
)

func newTestRuleset(t *testing.T, cfg *config) *nftRuleset {
	t.Helper()
	r, err := newRuleset(&nftables.Table{Name: "test"}, cfg)
	if err != nil {
		t.Fatalf("newRuleset: %v", err)
	}
	return r
}

func setByName(r *nftRuleset, name string) *nftables.Set {
	for _, set := range r.sets {
		if set.Name == name {
			return set
		}
	}
	return nil
}

func ruleHasSet(rule *nftables.Rule, name string) bool {
	for _, e := range rule.Exprs {
		if lookup, ok := e.(*expr.Lookup); ok && lookup.SetName == name {
			return true
		}
	}
	return false
}

func ruleIsDrop(rule *nftables.Rule) bool {
	for _, e := range rule.Exprs {
		if verdict, ok := e.(*expr.Verdict); ok && verdict.Kind == expr.VerdictDrop {
			return true
		}
	}
	return false
}

func ruleContains(rule *nftables.Rule, substr string) bool {
	for _, e := range rule.Exprs {
		if cmp, ok := e.(*expr.Cmp); ok && strings.Contains(string(cmp.Data), substr) {
			return true
		}
	}
	return false
}

func ruleHasIIFName(rule *nftables.Rule) bool {
	for _, e := range rule.Exprs {
		if meta, ok := e.(*expr.Meta); ok && meta.Key == expr.MetaKeyIIFNAME {
			return true
		}
	}
	return false
}

func TestNewRulesetAllowSetsAndOrder(t *testing.T) {
	cfg := &config{
		AllowLAN:        true,
		AllowInterfaces: []string{"tailscale0"},
		AllowPrefixes:   []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10"), netip.MustParsePrefix("fd7a:115c:a1e0::/48")},
	}
	r := newTestRuleset(t, cfg)
	allow4 := setByName(r, "allow4")
	allow6 := setByName(r, "allow6")
	if allow4 == nil || allow4.ID != 4 {
		t.Fatal("the allow4 set is missing or has the wrong ID")
	}
	if allow6 == nil || allow6.ID != 5 {
		t.Fatal("the allow6 set is missing or has the wrong ID")
	}
	for _, chainName := range []string{"postrouting", "forward"} {
		var chainRules []*nftables.Rule
		for _, rule := range r.rules {
			if rule.Chain.Name == chainName {
				chainRules = append(chainRules, rule)
			}
		}
		firstDNSDrop, lastAllow := -1, -1
		for i, rule := range chainRules {
			if ruleHasIIFName(rule) && (ruleHasSet(rule, "lan4") || ruleHasSet(rule, "lan6")) {
				// The allow-interface-to-LAN accept sits after the DNS drop on purpose.
				continue
			}
			if ruleContains(rule, "tailscale0") || ruleHasSet(rule, "allow4") || ruleHasSet(rule, "allow6") {
				lastAllow = i
			}
			if firstDNSDrop < 0 && ruleIsDrop(rule) && ruleHasSet(rule, "lan_dns_ports") {
				firstDNSDrop = i
			}
		}
		if firstDNSDrop < 0 {
			t.Fatalf("%s: the LAN DNS drop rule is missing", chainName)
		}
		if lastAllow < 0 {
			t.Fatalf("%s: no allow interface or allow CIDR rule found", chainName)
		}
		if lastAllow > firstDNSDrop {
			t.Errorf("%s: an allow rule (%d) sits after the LAN DNS drop (%d)", chainName, lastAllow, firstDNSDrop)
		}
	}
}

func TestAllowInterfaceIIFNameNeedsCtOrLookup(t *testing.T) {
	cfg := &config{
		AllowLAN:        true,
		AllowInterfaces: []string{"tailscale0"},
		AllowPrefixes:   []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10")},
	}
	r := newTestRuleset(t, cfg)
	for _, rule := range r.rules {
		if rule.Chain.Name != "postrouting" && rule.Chain.Name != "forward" {
			continue
		}
		if !ruleHasIIFName(rule) || !ruleContains(rule, "tailscale0") {
			continue
		}
		hasCt, hasLookup := false, false
		for _, e := range rule.Exprs {
			switch e.(type) {
			case *expr.Ct:
				hasCt = true
			case *expr.Lookup:
				hasLookup = true
			}
		}
		if !hasCt && !hasLookup {
			t.Errorf("%s: an allow interface rule matches IIFNAME tailscale0 with neither ct direction reply nor a destination set", rule.Chain.Name)
		}
	}
}

func TestLanResolversSkipAllowed(t *testing.T) {
	path := filepath.Join(t.TempDir(), "resolv.conf")
	content := "nameserver 192.168.1.1\nnameserver 192.168.2.1\n"
	if err := os.WriteFile(path, []byte(content), 0o644); err != nil {
		t.Fatal(err)
	}
	allow := []netip.Prefix{netip.MustParsePrefix("192.168.1.0/24")}
	got := lanResolvers(path, allow)
	if len(got) != 1 || got[0].String() != "192.168.2.1" {
		t.Fatalf("lanResolvers = %v, want [192.168.2.1]", got)
	}
	got = lanResolvers(path, nil)
	if len(got) != 2 {
		t.Fatalf("lanResolvers without the allow list = %v, want 2 resolvers", got)
	}
}

func TestDefaultRouteInterfaces(t *testing.T) {
	dir := t.TempDir()
	routePath := filepath.Join(dir, "route")
	routeContent := "Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n" +
		"eth0\t00000000\t0102A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n" +
		"wlan0\t0012A8C0\t0102A8C0\t0001\t0\t0\t600\t00FFFFFF\t0\t0\t0\n" +
		"tun0\t00000000\t0101A8C0\t0003\t0\t0\t50\t00000000\t0\t0\t0\n"
	if err := os.WriteFile(routePath, []byte(routeContent), 0o644); err != nil {
		t.Fatal(err)
	}
	v6Path := filepath.Join(dir, "ipv6_route")
	v6Content := "00000000000000000000000000000000 00 000000000000000000000000000000 00000000 00000000 00000000 00010001 00000000 00000000 00000000 00000000 eth0\n" +
		"20010db8000000000000000000000001 40 20010db8000000000000000000000000 00000000 00000000 00000000 00010001 00000000 00000000 00000000 00000000 wlan0\n" +
		"00000000000000000000000000000000 00 000000000000000000000000000000 00000000 00000000 00000000 00010001 00000000 00000000 00000000 00000000 tun0\n"
	if err := os.WriteFile(v6Path, []byte(v6Content), 0o644); err != nil {
		t.Fatal(err)
	}
	got := defaultRouteInterfaces(routePath, v6Path)
	for _, iface := range []string{"eth0", "tun0"} {
		if !got[iface] {
			t.Errorf("defaultRouteInterfaces missed %s: %v", iface, got)
		}
	}
	if got["wlan0"] {
		t.Errorf("wlan0 has no default route: %v", got)
	}
	empty := defaultRouteInterfaces(filepath.Join(dir, "missing-route"), filepath.Join(dir, "missing-ipv6-route"))
	if len(empty) != 0 {
		t.Errorf("missing route files must yield no interfaces: %v", empty)
	}
}
