//go:build windows

package boxmain

import "testing"

func TestWintunDeviceID(t *testing.T) {
	for _, testCase := range []struct {
		interfaceName string
		expected      string
	}{
		{"throne-tun", `SWD\Wintun\{4D1F5918-B803-12D4-F5F6-C1B87E0D628D}`},
		{"throne-tun-probe", `SWD\Wintun\{7DB61D66-783C-C996-F8D4-06DABAF8EB8C}`},
	} {
		if actual := wintunDeviceID(testCase.interfaceName); actual != testCase.expected {
			t.Fatalf("wintunDeviceID(%q) = %q, want %q", testCase.interfaceName, actual, testCase.expected)
		}
	}
}

func TestClassifyWintunDeviceStatus(t *testing.T) {
	for _, testCase := range []struct {
		name     string
		status   uint32
		problem  uint32
		expected wintunDeviceState
	}{
		{"live adapter", 0x180200a, 0, wintunDeviceLive},
		{"failed add", 0x1802400, 0x1f, wintunDeviceLeftover},
		{"needs class config", 0x1802400, 0x38, wintunDeviceLeftover},
		{"started with problem", 0x180200a, 0x16, wintunDeviceLeftover},
		{"present not started", 0x1802002, 0, wintunDeviceLeftover},
	} {
		if actual := classifyWintunDeviceStatus(testCase.status, testCase.problem); actual != testCase.expected {
			t.Fatalf("%s: classifyWintunDeviceStatus(%#x, %#x) = %d, want %d", testCase.name, testCase.status, testCase.problem, actual, testCase.expected)
		}
	}
}
