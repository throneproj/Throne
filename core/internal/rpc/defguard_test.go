package rpc

import (
	"encoding/hex"
	"encoding/json"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"ThroneCore/gen"
	"ThroneCore/internal/defguard"

	"google.golang.org/protobuf/proto"
)

// The bootstrap box has no inbounds. The test host is covered by the
// httptest certificate and resolves to the local server through dns-direct.
const edgeProbe = `{
	"log": {"disabled": true},
	"dns": {"servers": [{"type": "hosts", "tag": "dns-direct", "predefined": {"edge.example.com": "127.0.0.1"}}]},
	"outbounds": [{"type": "direct", "tag": "direct"}],
	"route": {"default_domain_resolver": "dns-direct", "final": "direct"}
}`

func prepareEdge(t *testing.T, url, config string) *gen.DefguardEdgeResponse {
	t.Helper()
	req, err := proto.Marshal(&gen.DefguardEdgeRequest{Operation: To("poll"), ProxyUrl: To(url), ProbeConfig: To(config)})
	if err != nil {
		t.Fatal(err)
	}
	// Exercise the actual RPC dispatch table, including method registration.
	data, err := dispatch("PrepareDefguardEdge", req)
	if err != nil {
		t.Fatal(err)
	}
	result := new(gen.DefguardEdgeResponse)
	if err := proto.Unmarshal(data, result); err != nil {
		t.Fatal(err)
	}
	if port := result.GetPort(); port < 1 || port > 65535 {
		t.Fatalf("invalid local port %d", port)
	}
	if token, err := hex.DecodeString(result.GetToken()); err != nil || len(token) != 32 {
		t.Fatal("expected a 32-byte hex-encoded ticket")
	}
	return result
}

func pollEdge(t *testing.T, edge *httptest.Server, url string, port int32, token string) defguard.Response {
	t.Helper()
	client, err := defguard.NewGuardedClient(int(port), token)
	if err != nil {
		t.Fatal(err)
	}
	defer client.CloseIdleConnections()
	client.Timeout = 3 * time.Second
	client.Transport.(*http.Transport).TLSClientConfig = edge.Client().Transport.(*http.Transport).TLSClientConfig.Clone()
	return defguard.Run(t.Context(), client, defguard.Request{
		Operation: "poll", ProxyURL: url, Body: json.RawMessage(`{"token":"test"}`),
	})
}

func TestPrepareDefguardEdgeColdStart(t *testing.T) {
	var calls atomic.Int32
	edge := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		if r.Method != "POST" || r.URL.Path != "/team/api/v1/poll" || r.TLS.ServerName != "edge.example.com" {
			t.Error("the helper lost the Edge hostname or operation")
		}
		w.Write([]byte(`{"device_config":{}}`))
	}))
	defer edge.Close()
	url := strings.Replace(edge.URL, "127.0.0.1", "edge.example.com", 1) + "/team"
	grant := prepareEdge(t, url, edgeProbe)
	res := pollEdge(t, edge, url, grant.GetPort(), grant.GetToken())
	if res.Error != "" || res.Status != http.StatusOK || string(res.Body) != `{"device_config":{}}` {
		t.Fatalf("cold-start poll failed: %+v", res)
	}
	if res := pollEdge(t, edge, url, grant.GetPort(), grant.GetToken()); res.Error == "" || calls.Load() != 1 {
		t.Fatal("a second connection reused the same grant")
	}
	if currentBox() != nil {
		t.Fatal("the bootstrap box became the running profile")
	}
}

func TestPrepareDefguardEdgeWrongToken(t *testing.T) {
	var connections atomic.Int32
	edge := httptest.NewUnstartedServer(http.NotFoundHandler())
	edge.Config.ConnState = func(_ net.Conn, state http.ConnState) {
		if state == http.StateNew {
			connections.Add(1)
		}
	}
	edge.StartTLS()
	defer edge.Close()
	grant := prepareEdge(t, edge.URL, edgeProbe)
	token := grant.GetToken()
	wrong := token[:63] + "0"
	if wrong == token {
		wrong = token[:63] + "1"
	}
	if res := pollEdge(t, edge, edge.URL, grant.GetPort(), wrong); res.Error == "" || connections.Load() != 0 {
		t.Fatal("the core must authenticate the local peer before dialing Edge")
	}
	// A stray connection must not consume the helper's grant.
	if res := pollEdge(t, edge, edge.URL, grant.GetPort(), token); res.Status != http.StatusNotFound || connections.Load() != 1 {
		t.Fatal("the authenticated helper could not reach the mock server after a wrong token")
	}
}

func TestPrepareDefguardEdgeRejectsInvalidRequests(t *testing.T) {
	for _, tc := range []struct{ name, operation, url, config string }{
		{"no running profile or probe", "poll", "https://127.0.0.1", ""},
		{"unknown operation", "other", "https://127.0.0.1", edgeProbe},
		{"local operation", "keygen", "https://127.0.0.1", edgeProbe},
		{"plaintext", "poll", "http://127.0.0.1", edgeProbe},
		{"credentials", "poll", "https://user:pass@127.0.0.1", edgeProbe},
		{"query", "poll", "https://127.0.0.1/?key=value", edgeProbe},
	} {
		t.Run(tc.name, func(t *testing.T) {
			res, err := globalServer.PrepareDefguardEdge(t.Context(), &gen.DefguardEdgeRequest{
				Operation: To(tc.operation), ProxyUrl: To(tc.url), ProbeConfig: To(tc.config),
			})
			if err == nil || res.GetPort() != 0 || res.GetToken() != "" {
				t.Fatal("invalid request received a connection grant")
			}
		})
	}
}

func TestPrepareDefguardEdgeRespectsRunningProfile(t *testing.T) {
	// An explicit rejection in the running box must win even if the caller
	// supplies a usable direct bootstrap config.
	const reject = `{
		"log": {"disabled": true},
		"outbounds": [{"type": "direct", "tag": "direct"}],
		"route": {"rules": [{"network": "tcp", "action": "reject"}], "final": "direct"}
	}`
	for _, tc := range []struct {
		name, running, probe string
		allow, stop          bool
	}{
		{"running without probe", edgeProbe, "", true, false},
		{"reject with probe", reject, edgeProbe, false, false},
		{"stopped before handshake", edgeProbe, edgeProbe, false, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			env, err := prepareTestEnv(false, false, "", nil, tc.running, nil, false, "")
			if err != nil {
				t.Fatal(err)
			}
			defer env.Close()
			setBoxInstance(env.Box, nil, nil)
			defer setBoxInstance(nil, nil, nil)
			var calls atomic.Int32
			edge := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				calls.Add(1)
				w.Write([]byte(`{}`))
			}))
			defer edge.Close()
			grant := prepareEdge(t, edge.URL, tc.probe)
			if tc.stop {
				setBoxInstance(nil, nil, nil)
			}
			res := pollEdge(t, edge, edge.URL, grant.GetPort(), grant.GetToken())
			if tc.allow && (res.Error != "" || calls.Load() != 1) {
				t.Fatalf("poll through running profile failed: %+v", res)
			}
			if !tc.allow && (res.Error == "" || calls.Load() != 0) {
				t.Fatal("poll bypassed a profile rejection or used a stale grant")
			}
		})
	}
}
