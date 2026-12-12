package main

import (
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestWebSSOIndependentLogin(t *testing.T) {
	t.Setenv("SSO_LAN_HTTP_IP", "")
	v, admin := env(t)
	t.Setenv("SSO_ISSUER", "http://127.0.0.1:1") // no discovery service
	t.Setenv("SSO_CLIENT_ID", "vault-test")
	t.Setenv("SSO_CLIENT_SECRET", "fixture")
	t.Setenv("SSO_REDIRECT_URI", "https://vault.example:8443/sso/callback")
	t.Setenv("SSO_SUBJECT", "")
	handler := v.handler()
	const site = "https://vault.example:8443"
	get := func(url string, loggedIn bool) *httptest.ResponseRecorder {
		req := httptest.NewRequest("GET", url, nil)
		if loggedIn {
			req.AddCookie(&http.Cookie{Name: sessionCookie, Value: admin.cookie})
		}
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, req)
		return w
	}
	if obj(get(site+"/sso/status", false))["enabled"] != false ||
		get(site+"/sso/login", false).Header().Get("Location") != "/" ||
		get(site+"/sso/callback", false).Code != http.StatusNotFound {
		t.Fatal("incomplete SSO setup should leave local login available")
	}
	t.Setenv("SSO_SUBJECT", "vault-owner")
	handler = v.handler()
	if obj(get(site+"/sso/status", false))["enabled"] != true ||
		obj(get("https://localhost/sso/status", false))["enabled"] != false {
		t.Fatal("only the configured HTTPS host should offer SSO")
	}
	if get(site+"/sso/login", true).Header().Get("Location") != "/" {
		t.Fatal("local session should not depend on discovery")
	}
	before := v.num("SELECT COUNT(*) FROM sessions")
	for _, path := range []string{"/sso/login", "/sso/callback?code=fixture&state=fixture"} {
		w := get(site+path, false)
		if w.Code != http.StatusSeeOther || w.Header().Get("Location") != "/?sso=failed" ||
			w.Header().Get("Referrer-Policy") != "no-referrer" || len(w.Result().Cookies()) != 0 {
			t.Fatal("invalid or unavailable SSO must return to the local login page")
		}
	}
	if v.num("SELECT COUNT(*) FROM sessions") != before {
		t.Fatal("failed SSO changed local sessions")
	}
	admin.req("DELETE", "sessions/current", nil, 200)
	admin.req("GET", "settings", nil, 401)
	admin.login()
	admin.req("GET", "settings", nil, 200)
	device, _ := admin.pair()
	device.req("GET", "settings", nil, 403)
}
