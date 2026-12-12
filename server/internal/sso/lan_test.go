package sso

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

const (
	testIP     = "192.168.1.42"
	testIssuer = "http://" + testIP + "/realms/home"
	testVault  = "https://" + testIP + ":8443"
)

func TestLANConfig(t *testing.T) {
	for _, tc := range []struct {
		ip string
		ok bool
	}{
		{testIP, true}, {"10.0.0.10", true}, {"172.16.0.1", true}, {"172.31.255.10", true},
		{"172.32.0.1", false}, {"127.0.0.1", false}, {"169.254.0.1", false}, {"8.8.8.8", false},
		{"::ffff:192.168.1.42", false}, {"192.168.1.42:80", false}, {"vault.lan", false},
		{"192.168.1.42,10.1.0.1", false}, {"192.168.1.0/24", false},
	} {
		configure(t, "http://"+tc.ip+"/realms/home")
		t.Setenv("SSO_LAN_HTTP_IP", tc.ip)
		t.Setenv("SSO_REDIRECT_URI", "https://"+tc.ip+":8443/sso/callback")
		if (FromEnv("test") != nil) != tc.ok {
			t.Errorf("unexpected address policy for %q", tc.ip)
		}
	}
	for _, tc := range []struct{ ip, issuer, vault string }{
		{"", testIssuer, testVault},
		{"192.168.1.43", testIssuer, testVault},
		{testIP, "http://192.168.1.43/realms/home", testVault},
		{testIP, testIssuer + "/", testVault},
		{testIP, testIssuer + "?q", testVault},
		{testIP, "http://id.example.org/realms/home", testVault},
		{testIP, testIssuer, "https://192.168.1.43:8443"},
		{testIP, testIssuer, "https://192.168.1.42:0"},
		{testIP, testIssuer, "https://192.168.1.42:65536"},
		{testIP, testIssuer, "https://192.168.1.42:08443"},
		{testIP, testIssuer, "https://192.168.1.42"},
		{testIP, testIssuer, "http://192.168.1.42:8443"},
	} {
		configure(t, tc.issuer)
		t.Setenv("SSO_LAN_HTTP_IP", tc.ip)
		t.Setenv("SSO_REDIRECT_URI", tc.vault+"/sso/callback")
		if FromEnv("test") != nil {
			t.Errorf("accepted mismatched LAN configuration %v", tc)
		}
	}
}

func TestLANRealmAndPort(t *testing.T) {
	const base = "http://" + testIP + "/realms/"
	const callback = "https://" + testIP + ":19444/sso/callback"
	configure(t, base+"vault-check-0123456789ab")
	t.Setenv("SSO_LAN_HTTP_IP", testIP)
	t.Setenv("SSO_REDIRECT_URI", callback)
	c := FromEnv("test")
	if !c.Secure() || !c.MatchesHost(testIP+":19444") || c.MatchesHost(testIP+":8443") {
		t.Fatal("LAN callback must match the configured HTTPS port")
	}
	if !validLANConfig(testIP, base+strings.Repeat("Z_0-", 16), callback) {
		t.Fatal("expected a valid 64-character realm")
	}
	for _, realm := range []string{"", ".", "../home", "one/two", "home%2Ftest", "sso!", strings.Repeat("a", 65)} {
		if validLANConfig(testIP, base+realm, callback) {
			t.Errorf("accepted invalid realm %q", realm)
		}
	}
	for _, suffix := range []string{"?", "?next=/", "#", "/"} {
		if validLANConfig(testIP, testIssuer, callback+suffix) {
			t.Errorf("accepted invalid callback suffix %q", suffix)
		}
	}
}

type mockDiscovery map[string]any

func (m mockDiscovery) RoundTrip(*http.Request) (*http.Response, error) {
	body, _ := json.Marshal(m)
	return &http.Response{StatusCode: 200, Body: io.NopCloser(strings.NewReader(string(body))), Header: http.Header{"Content-Type": {"application/json"}}}, nil
}

func TestLANDiscovery(t *testing.T) {
	configure(t, testIssuer)
	t.Setenv("SSO_LAN_HTTP_IP", testIP)
	t.Setenv("SSO_REDIRECT_URI", testVault+"/sso/callback")
	c := FromEnv("test")
	if !c.Secure() || !c.MatchesHost(testIP+":8443") {
		t.Fatal("expected original secure Vault origin")
	}
	transport := c.httpClient.Transport.(*http.Transport)
	if transport.Proxy != nil || c.httpClient.CheckRedirect(nil, nil) != http.ErrUseLastResponse {
		t.Fatal("LAN requests must be direct and never follow redirects")
	}
	for _, addr := range []string{"192.168.1.43:80", "example.org:80", testIP + ":8080"} {
		if _, err := transport.DialContext(context.Background(), "tcp", addr); err != errLogin {
			t.Fatal("allowed an unregistered destination")
		}
	}
	for _, key := range []string{"", "issuer", "authorization_endpoint", "token_endpoint", "jwks_uri", "userinfo_endpoint", "end_session_endpoint", "check_session_iframe", "mtls_endpoint_aliases"} {
		metadata := mockDiscovery{
			"issuer": testIssuer, "authorization_endpoint": testIssuer + "/auth",
			"token_endpoint": testIssuer + "/token", "jwks_uri": testIssuer + "/keys",
			"mtls_endpoint_aliases": map[string]string{"token_endpoint": testIssuer + "/token"},
		}
		if key == "mtls_endpoint_aliases" {
			metadata[key] = map[string]string{"token_endpoint": "http://192.168.1.43/token"}
		} else if key != "" {
			metadata[key] = "http://192.168.1.42:8000/other"
		}
		c := FromEnv("test")
		c.httpClient.Transport = metadata
		rec := httptest.NewRecorder()
		err := c.Start(rec, httptest.NewRequest("GET", testVault+"/sso/login", nil))
		if key != "" {
			if err == nil || rec.Header().Get("Set-Cookie") != "" {
				t.Errorf("untrusted discovery value for %s", key)
			}
			continue
		}
		if err != nil || !strings.HasPrefix(rec.Header().Get("Location"), testIssuer+"/auth?") {
			t.Fatal("LAN discovery failed")
		}
		ck := rec.Result().Cookies()[0]
		if !ck.Secure || !ck.HttpOnly || ck.Name != "__Host-test" || ck.SameSite != http.SameSiteLaxMode {
			t.Fatal("LAN issuer changed secure callback cookie requirements")
		}
	}
}
