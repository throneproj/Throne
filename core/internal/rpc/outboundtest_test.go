package rpc

import (
	"errors"
	"testing"

	"ThroneCore/gen"

	"github.com/sagernet/sing-box/adapter"
	"google.golang.org/protobuf/proto"
)

type testOutbound struct {
	adapter.Outbound
	tag, kind string
}

func (o testOutbound) Tag() string  { return o.tag }
func (o testOutbound) Type() string { return o.kind }

type testOutbounds struct {
	adapter.OutboundManager
	exits map[string]adapter.Outbound
}

func (m testOutbounds) Outbound(tag string) (adapter.Outbound, bool) {
	exit, ok := m.exits[tag]
	return exit, ok
}

func TestSelectedWireGuard(t *testing.T) {
	wg := testOutbound{tag: "route-1", kind: "wireguard"}
	outbounds := testOutbounds{exits: map[string]adapter.Outbound{
		"route-1": wg,
		"route-2": testOutbound{tag: "route-2", kind: "direct"},
		"proxy":   testOutbound{tag: "proxy", kind: "wireguard"},
		"alias":   wg,
	}}
	got, err := selectedWireGuard(outbounds, "route-1")
	if err != nil || got != wg {
		t.Fatalf("wrong target: %v, %v", got, err)
	}
	for _, tag := range []string{"missing", "route-2", "alias"} {
		if _, err := selectedWireGuard(outbounds, tag); err == nil {
			t.Fatalf("accepted %q", tag)
		}
	}
}

func TestNamedProbeDispatch(t *testing.T) {
	for _, tc := range []struct {
		name              string
		current, fallback bool
		tags              []string
	}{
		{"cold", false, false, []string{"route-1"}},
		{"default", true, true, []string{"route-1"}},
		{"no tag", true, false, nil},
		{"empty", true, false, []string{""}},
		{"multiple", true, false, []string{"route-1", "proxy"}},
		{"stopped", true, false, []string{"route-1"}},
	} {
		for method, req := range map[string]proto.Message{
			"TestOutbound":      &gen.TestReq{TestCurrent: To(tc.current), UseDefaultOutbound: To(tc.fallback), OutboundTags: tc.tags},
			"SpeedTestOutbound": &gen.SpeedTestRequest{TestCurrent: To(tc.current), UseDefaultOutbound: To(tc.fallback), OutboundTags: tc.tags},
		} {
			t.Run(method+"/"+tc.name, func(t *testing.T) {
				payload, err := proto.Marshal(req)
				if err != nil {
					t.Fatal(err)
				}
				_, err = dispatch(method, payload)
				if tc.name == "stopped" {
					if !errors.Is(err, errInstanceNotRunning) {
						t.Fatalf("expected stopped, got %v", err)
					}
				} else if err == nil || err.Error() != "expected one explicit live outbound" {
					t.Fatalf("invalid test target: %v", err)
				}
			})
		}
	}
}
