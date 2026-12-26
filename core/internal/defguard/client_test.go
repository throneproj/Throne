package defguard

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestEnrollment(t *testing.T) {
	calls := 0
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls++
		switch r.URL.Path {
		case "/api/v1/enrollment/start":
			if r.Header.Get("Cookie") != "" {
				t.Fatal("initial request has cookie")
			}
			w.Header().Set("Set-Cookie", "defguard_proxy=test; Secure; HttpOnly")
			w.Write([]byte(`{"user":{"is_active":true}}`))
		case "/api/v1/enrollment/create_device":
			if r.Header.Get("Cookie") != "defguard_proxy=test" {
				t.Fatal("session not forwarded")
			}
			w.Write([]byte(`{"configs":[]}`))
		default:
			t.Fatalf("unexpected path %v", r.URL.Path)
		}
	}))
	defer s.Close()
	c := s.Client()
	c.CheckRedirect = NewClient().CheckRedirect
	res := Run(context.Background(), c, Request{Operation: "enrollment_start", ProxyURL: s.URL, Body: json.RawMessage(`{"token":"test"}`)})
	if res.Error != "" || res.Cookie != "defguard_proxy=test" {
		t.Fatalf("start failed: %+v", res)
	}
	res = Run(context.Background(), c, Request{Operation: "enrollment_create_device", ProxyURL: s.URL, Cookie: res.Cookie, Body: json.RawMessage(`{"name":"test","pubkey":"test"}`)})
	if res.Error != "" || calls != 2 {
		t.Fatalf("device creation failed: %+v", res)
	}
}

func TestEnrollmentRejection(t *testing.T) {
	for _, tc := range []struct {
		status       int
		body, reason string
	}{
		{400, `{"error":"password not strong enough","code":null,"detail":"sensitive"}`, "weak_password"},
		{400, `{"error":"password required for this user"}`, "password_required"},
		{400, `{"error":"user already enrolled"}`, "already_enrolled"},
		{400, `{"error":"user already activated"}`, "already_enrolled"},
		{400, `{"error":"Code invalid"}`, "invalid_code"},
		{400, `{"error":"Email code invalid"}`, "invalid_code"},
		{401, `{"error":"Session expired"}`, "invalid_session"},
		{403, `{"error":"user is disabled"}`, "disabled"},
		{409, `{"error":"Device name already exists"}`, "name_taken"},
		{400, `{"error":"password not strong enough: sensitive"}`, ""},
		{400, `{"error":"password not strong enough"}` + strings.Repeat(" ", 8192), ""},
		{422, "sensitive", ""},
		{503, `{"error":"password not strong enough"}`, ""},
	} {
		s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Set-Cookie", "defguard_proxy=sensitive; Secure")
			w.WriteHeader(tc.status)
			w.Write([]byte(tc.body))
		}))
		res := Run(t.Context(), s.Client(), Request{Operation: "enrollment_activate_user",
			ProxyURL: s.URL, Cookie: "defguard_proxy=test", Body: json.RawMessage(`{}`)})
		s.Close()
		if res.Status != tc.status || res.Reason != tc.reason || res.Error == "" ||
			strings.Contains(res.Error, "sensitive") || res.Cookie != "" || res.Body != nil {
			t.Errorf("expected status %d and reason %q, got %+v", tc.status, tc.reason, res)
		}
	}
}

func TestLocationRefresh(t *testing.T) {
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var body map[string]string
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil || len(body) != 1 {
			t.Error("unexpected refresh payload")
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		switch r.URL.Path {
		case "/api/v1/enrollment/network_info":
			if r.Header.Get("Cookie") != "defguard_proxy=session" || body["pubkey"] != "public" {
				t.Error("invalid session or public key")
			}
			w.Write([]byte(`{"configs":[],"token":"first"}`))
		case "/api/v1/poll":
			if r.Header.Get("Cookie") != "" || body["token"] != "first" {
				t.Error("unexpected enrollment cookie or polling token")
			}
			w.Write([]byte(`{"device_config":{"configs":[],"token":"second"}}`))
		default:
			t.Errorf("unexpected refresh path %v", r.URL.Path)
		}
	}))
	defer s.Close()
	req := Request{Operation: "enrollment_network_info", ProxyURL: s.URL, Body: json.RawMessage(`{"pubkey":"public"}`)}
	for _, cookie := range []string{"", "defguard_proxy=", "other=session", "defguard_proxy=session; other=x"} {
		req.Cookie = cookie
		if res := Run(t.Context(), s.Client(), req); res.Error == "" || res.Status != 0 {
			t.Fatal("invalid enrollment session was sent")
		}
	}
	req.Cookie = "defguard_proxy=session"
	if res := Run(t.Context(), s.Client(), req); res.Error != "" || string(res.Body) != `{"configs":[],"token":"first"}` {
		t.Fatal("could not refresh an enrolled device")
	}
	req.Operation = "poll"
	req.Body = json.RawMessage(`{"token":"first"}`)
	if res := Run(t.Context(), s.Client(), req); res.Error != "" || string(res.Body) != `{"device_config":{"configs":[],"token":"second"}}` {
		t.Fatal("polling token rotation failed")
	}
}

func TestMFARejectionAndPSK(t *testing.T) {
	key := base64.StdEncoding.EncodeToString([]byte(strings.Repeat("k", 32)))
	for _, tc := range []struct {
		status    int
		body      string
		wantError bool
	}{{401, `{"error":"bad code"}`, true}, {200, `{}`, true}, {200, `{"preshared_key":"` + key + `"}`, false}} {
		s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path != "/api/v1/client-mfa/finish" {
				t.Fatal(r.URL.Path)
			}
			w.WriteHeader(tc.status)
			w.Write([]byte(tc.body))
		}))
		res := Run(context.Background(), s.Client(), Request{Operation: "mfa_finish", ProxyURL: s.URL, Body: json.RawMessage(`{"token":"test","code":"123456"}`)})
		s.Close()
		if (res.Error != "") != tc.wantError {
			t.Fatalf("unexpected result: %+v", res)
		}
	}
}

func TestRejectHTTPAndRedirect(t *testing.T) {
	res := Run(context.Background(), NewClient(), Request{Operation: "enrollment_start", ProxyURL: "http://example.org", Body: json.RawMessage(`{}`)})
	if res.Error == "" {
		t.Fatal("plaintext allowed")
	}
	reached := false
	target := httptest.NewTLSServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) { reached = true }))
	defer target.Close()
	src := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, target.URL, 307) }))
	defer src.Close()
	c := src.Client()
	c.CheckRedirect = NewClient().CheckRedirect
	res = Run(context.Background(), c, Request{Operation: "enrollment_start", ProxyURL: src.URL, Body: json.RawMessage(`{"token":"test"}`)})
	if res.Error == "" || reached {
		t.Fatal("redirect accepted")
	}
}

func TestKeygen(t *testing.T) {
	r := Run(context.Background(), NewClient(), Request{Operation: "keygen"})
	var keys map[string]string
	json.Unmarshal(r.Body, &keys)
	if r.Error != "" || !ValidKey(keys["private_key"]) || !ValidKey(keys["public_key"]) || keys["private_key"] == keys["public_key"] {
		t.Fatal("invalid key pair")
	}
}

func TestMultiStepCodeFlow(t *testing.T) {
	key := base64.StdEncoding.EncodeToString([]byte(strings.Repeat("k", 32)))
	step := 0
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("defguard-client-version") != "2.2.0" {
			t.Fatal("missing compatibility header")
		}
		var body map[string]any
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			t.Fatal(err)
		}
		switch step {
		case 0:
			if r.URL.Path != "/api/v1/mfa-flow/start" || len(body["selected_methods"].([]any)) != 2 {
				t.Fatal(r.URL.Path)
			}
			w.Write([]byte(`{"outcome":{"Accepted":{"token":"token","first_step":{"step_attempt_id":"one"}}}}`))
		case 1:
			if r.URL.Path != "/api/v1/mfa-flow/step-finish" || body["step_attempt_id"] != "one" {
				t.Fatal("wrong first step")
			}
			w.Write([]byte(`{"result":{"outcome":{"Advanced":{"next_step":1}}}}`))
		case 2:
			if r.URL.Path != "/api/v1/mfa-flow/step-start" {
				t.Fatal(r.URL.Path)
			}
			w.Write([]byte(`{"started":{"step_attempt_id":"two"}}`))
		case 3:
			if body["step_attempt_id"] != "two" {
				t.Fatal("wrong second step")
			}
			w.Write([]byte(`{"result":{"outcome":{"Completed":{"preshared_key":"` + key + `"}}}}`))
		default:
			t.Fatal("unexpected request")
		}
		step++
	}))
	defer server.Close()
	inputs := []Request{
		{Operation: "mfa_flow_start", Body: json.RawMessage(`{"location_id":1,"pubkey":"pk","selected_methods":[0,1]}`)},
		{Operation: "mfa_step_finish", Body: json.RawMessage(`{"token":"token","step_attempt_id":"one","submission":{"Code":{"code":"123456"}}}`)},
		{Operation: "mfa_step_start", Body: json.RawMessage(`{"token":"token","method":1}`)},
		{Operation: "mfa_step_finish", Body: json.RawMessage(`{"token":"token","step_attempt_id":"two","submission":{"Code":{"code":"654321"}}}`)},
	}
	for _, req := range inputs {
		req.ProxyURL = server.URL
		res := Run(context.Background(), server.Client(), req)
		if res.Error != "" {
			t.Fatal(res.Error)
		}
	}
	if step != 4 {
		t.Fatal("incomplete exchange")
	}
}

func TestSSOPending(t *testing.T) {
	s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(428) }))
	defer s.Close()
	res := Run(context.Background(), s.Client(), Request{Operation: "mfa_finish", ProxyURL: s.URL, Body: json.RawMessage(`{"token":"token","code":null}`)})
	if res.Status != 428 || res.Error == "" {
		t.Fatal("pending SSO cannot authorize")
	}
}

func TestRejectionOfUnknownOperation(t *testing.T) {
	res := Run(context.Background(), NewClient(), Request{Operation: "download", ProxyURL: "https://example.org", Body: json.RawMessage(`{}`)})
	if res.Error == "" {
		t.Fatal("unknown operation accepted")
	}
}
