package guard

import (
	"net/netip"
	"strings"
	"testing"
)

func TestParseAllowCIDRsValid(t *testing.T) {
	prefixes, err := parseAllowCIDRs([]string{" 10.0.0.0/8 ", "192.168.1.1", "fd00::/8", "fd00::2", "10.1.2.3/8"})
	if err != nil {
		t.Fatalf("parseAllowCIDRs: %v", err)
	}
	want := []string{"10.0.0.0/8", "192.168.1.1/32", "fd00::/8", "fd00::2/128"}
	if len(prefixes) != len(want) {
		t.Fatalf("got %d prefixes, want %d: %v", len(prefixes), len(want), prefixes)
	}
	for i, prefix := range prefixes {
		if prefix.String() != want[i] {
			t.Errorf("prefix %d = %s, want %s", i, prefix, want[i])
		}
	}
}

func TestParseAllowCIDRsSplitDefaultSets(t *testing.T) {
	bad := [][]string{
		{"0.0.0.0/1", "128.0.0.0/1"},
		{"::/1", "8000::/1"},
		{"0.0.0.0/2", "64.0.0.0/2", "128.0.0.0/2", "192.0.0.0/2"},
		{"2000::/3"},
		{"0.0.0.0/1", "128.0.0.0/2", "192.0.0.0/3"},
	}
	for _, entries := range bad {
		if _, err := parseAllowCIDRs(entries); err == nil {
			t.Errorf("parseAllowCIDRs accepted the split default set %v", entries)
		}
	}
	good := [][]string{
		{"fd7a:115c:a1e0::ffff:1", "2001:db8::ffff:1/128"},
	}
	for _, entries := range good {
		if _, err := parseAllowCIDRs(entries); err != nil {
			t.Errorf("parseAllowCIDRs rejected the valid set %v: %v", entries, err)
		}
	}
}

func TestParseAllowCIDRsRejections(t *testing.T) {
	bad := []string{
		"0.0.0.0/0",
		"::/0",
		"10.0.0.1/0",
		"not-a-cidr",
		"",
		"   ",
		"fe80::1%eth0",
		"::ffff:192.0.2.1/128",
		"0:0:0:0:0:ffff:192.0.2.1",
		"::0:ffff:192.0.2.1",
	}
	for _, entry := range bad {
		if _, err := parseAllowCIDRs([]string{entry}); err == nil {
			t.Errorf("parseAllowCIDRs accepted the bad entry %q", entry)
		}
	}
}

func TestValidateAllowInterface(t *testing.T) {
	for _, goos := range []string{"linux", "darwin"} {
		for _, name := range []string{"tailscale0", "utun4", "wg-0.1"} {
			if err := validateAllowInterface(name, goos); err != nil {
				t.Errorf("validateAllowInterface(%q, %s) rejected %q", name, goos, name)
			}
		}
		for _, name := range []string{"", " ", "eth0;id", "eth 0", "Corp, VPN", strings.Repeat("a", 16)} {
			if err := validateAllowInterface(name, goos); err == nil {
				t.Errorf("validateAllowInterface(%q, %s) accepted %q", name, goos, name)
			}
		}
	}
	for _, name := range []string{"Tailscale", "Corp VPN 2", "Ethernet"} {
		if err := validateAllowInterface(name, "windows"); err != nil {
			t.Errorf("validateAllowInterface(%q, windows) rejected %q: %v", name, name, err)
		}
	}
	for _, name := range []string{"", "   ", "eth\n0", "a\x00b", "a\x7fb", "a\u009bb", "Corp, VPN", strings.Repeat("a", 257)} {
		if err := validateAllowInterface(name, "windows"); err == nil {
			t.Errorf("validateAllowInterface(%q, windows) accepted %q", name, name)
		}
	}
	if err := validateAllowInterface(strings.Repeat("ы", 129), "windows"); err != nil {
		t.Errorf("validateAllowInterface rejected 129 Cyrillic runes on windows: %v", err)
	}
	if err := validateAllowInterface(strings.Repeat("ы", 257), "windows"); err == nil {
		t.Error("validateAllowInterface accepted 257 Cyrillic runes on windows")
	}
}

func TestSplitPrefixes(t *testing.T) {
	v4, v6 := splitPrefixes([]netip.Prefix{
		netip.MustParsePrefix("100.64.0.0/10"),
		netip.MustParsePrefix("fd7a:115c:a1e0::/48"),
	})
	if len(v4) != 1 || v4[0].String() != "100.64.0.0/10" {
		t.Errorf("splitPrefixes v4 = %v, want [100.64.0.0/10]", v4)
	}
	if len(v6) != 1 || v6[0].String() != "fd7a:115c:a1e0::/48" {
		t.Errorf("splitPrefixes v6 = %v, want [fd7a:115c:a1e0::/48]", v6)
	}
}

func TestParseConfigAllowFields(t *testing.T) {
	cfg, err := parseConfig(`{"allow_lan":true,"allow_cidrs":["100.64.0.0/10","192.168.1.1"],"allow_interfaces":["tailscale0"," tailscale0 ","eth0"]}`)
	if err != nil {
		t.Fatalf("parseConfig: %v", err)
	}
	wantPrefixes := []string{"100.64.0.0/10", "192.168.1.1/32"}
	if len(cfg.AllowPrefixes) != len(wantPrefixes) {
		t.Fatalf("AllowPrefixes = %v, want %v", cfg.AllowPrefixes, wantPrefixes)
	}
	for i, prefix := range cfg.AllowPrefixes {
		if prefix.String() != wantPrefixes[i] {
			t.Errorf("AllowPrefixes[%d] = %s, want %s", i, prefix, wantPrefixes[i])
		}
	}
	wantIfaces := []string{"tailscale0", "eth0"}
	if len(cfg.AllowInterfaces) != len(wantIfaces) {
		t.Fatalf("AllowInterfaces = %v, want %v", cfg.AllowInterfaces, wantIfaces)
	}
	for i, name := range cfg.AllowInterfaces {
		if name != wantIfaces[i] {
			t.Errorf("AllowInterfaces[%d] = %q, want %q", i, name, wantIfaces[i])
		}
	}
}
