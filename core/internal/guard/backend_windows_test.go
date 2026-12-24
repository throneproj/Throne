//go:build windows

package guard

import (
	"net/netip"
	"runtime"
	"testing"
)

func TestWFPWeights(t *testing.T) {
	if weightApp > 15 {
		t.Fatalf("weightApp = %d exceeds the FWP_UINT8 limit", weightApp)
	}
	if !(weightApp > weightTun && weightTun > weightLoopback && weightLoopback > weightAllow && weightAllow > weightLANDNS && weightLANDNS > weightLAN && weightLAN > weightLink && weightLink > weightAPI && weightAPI > weightBlock) {
		t.Fatalf("the weights are not in order: %d %d %d %d %d %d %d %d %d", weightApp, weightTun, weightLoopback, weightAllow, weightLANDNS, weightLAN, weightLink, weightAPI, weightBlock)
	}
	if weightBlock != 0 {
		t.Fatalf("weightBlock = %d, want 0", weightBlock)
	}
}

func TestBaseRulesAllowCIDRsWhenLANOff(t *testing.T) {
	cfg := &config{
		AllowLAN:      false,
		AllowPrefixes: []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10"), netip.MustParsePrefix("fd7a:115c:a1e0::/48")},
	}
	var pin runtime.Pinner
	defer pin.Unpin()
	rules := baseRules(cfg, nil, &pin)
	found := 0
	for _, rule := range rules {
		if rule.weight == weightAllow {
			found++
		}
	}
	if found != 4 {
		t.Fatalf("baseRules emitted %d weightAllow rules, want 4", found)
	}
}

func TestAllowInterfaceRules(t *testing.T) {
	adapters := []tunAdapter{{luid: 0x1000, index: 23}}
	var pin runtime.Pinner
	defer pin.Unpin()
	rules := allowInterfaceRules(adapters, nil, false, &pin)
	if len(rules) != 2 {
		t.Fatalf("allowInterfaceRules emitted %d rules, want 2", len(rules))
	}
	for _, rule := range rules {
		if rule.weight != weightAllow {
			t.Errorf("rule %q has weight %d, want %d", rule.name, rule.weight, weightAllow)
		}
		if rule.action != fwpActionPermit {
			t.Errorf("rule %q has the wrong action", rule.name)
		}
	}
}

func TestAllowInterfaceForwardFromNeedsDestination(t *testing.T) {
	adapters := []tunAdapter{{luid: 0x1000, index: 23}}
	var pin runtime.Pinner
	defer pin.Unpin()
	for _, tc := range []struct {
		name          string
		allowPrefixes []netip.Prefix
		allowLAN      bool
		wantFrom      int
	}{
		{"no destinations", nil, false, 0},
		{"allow CIDRs v4 and v6", []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10"), netip.MustParsePrefix("fd7a:115c:a1e0::/48")}, false, 2},
		{"allow CIDRs plus LAN", []netip.Prefix{netip.MustParsePrefix("100.64.0.0/10")}, true, 2},
		{"LAN only", nil, true, 2},
	} {
		rules := allowInterfaceRules(adapters, tc.allowPrefixes, tc.allowLAN, &pin)
		from := 0
		for _, rule := range rules {
			if rule.name != "permit forwarding from allowed interfaces" {
				continue
			}
			from++
			hasDestination := false
			for _, cond := range rule.conditions {
				if cond.fieldKey == conditionIPDestinationAddress {
					hasDestination = true
				}
			}
			if !hasDestination {
				t.Errorf("%s: the forward-from rule has no destination condition", tc.name)
			}
		}
		if from != tc.wantFrom {
			t.Errorf("%s: %d forward-from rules, want %d", tc.name, from, tc.wantFrom)
		}
	}
}
