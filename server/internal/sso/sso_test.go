package sso

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"
)

const redirect = "https://panel.example/sso/callback"

func configure(t *testing.T, issuer string) {
	t.Helper()
	t.Setenv("SSO_LAN_HTTP_IP", "")
	t.Setenv("SSO_ISSUER", issuer)
	t.Setenv("SSO_CLIENT_ID", "panel")
	t.Setenv("SSO_CLIENT_SECRET", "test-secret")
	t.Setenv("SSO_REDIRECT_URI", redirect)
	t.Setenv("SSO_SUBJECT", "owner")
}

func TestConfiguration(t *testing.T) {
	for key, value := range map[string]string{
		"SSO_ISSUER": "http://accounts.example", "SSO_CLIENT_ID": "", "SSO_CLIENT_SECRET": "",
		"SSO_REDIRECT_URI": "https://panel.example/unregistered", "SSO_SUBJECT": " ",
	} {
		configure(t, "https://accounts.example")
		t.Setenv(key, value)
		if FromEnv("test") != nil {
			t.Fatalf("accepted invalid %s", key)
		}
	}
	configure(t, "https://accounts.example")
	c := FromEnv("test")
	if !c.Secure() || !c.MatchesHost("panel.example") || c.MatchesHost("other.example") {
		t.Fatal("unexpected callback origin policy")
	}
}

func TestAuthorizationCode(t *testing.T) {
	public, key, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	enc := base64.RawURLEncoding.EncodeToString
	h := http.NewServeMux()
	server := httptest.NewServer(h)
	defer server.Close()
	issuer := server.URL
	h.HandleFunc("/.well-known/openid-configuration", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]any{
			"issuer": issuer, "authorization_endpoint": issuer + "/authorize",
			"token_endpoint": issuer + "/token", "jwks_uri": issuer + "/keys",
			"id_token_signing_alg_values_supported": []string{"EdDSA"},
		})
	})
	h.HandleFunc("/keys", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]any{"keys": []map[string]string{
			{"kty": "OKP", "crv": "Ed25519", "x": enc(public), "kid": "test"},
		}})
	})
	h.HandleFunc("/token", func(w http.ResponseWriter, r *http.Request) {
		id, secret, ok := r.BasicAuth()
		if !ok || id != "panel" || secret != "test-secret" || r.FormValue("redirect_uri") != redirect {
			t.Error("unexpected client credentials or callback")
		}
		// The fixture's authorization code carries the expected nonce and challenge.
		parts := strings.Split(r.FormValue("code"), ".")
		challenge := sha256.Sum256([]byte(r.FormValue("code_verifier")))
		if len(parts) != 3 || enc(challenge[:]) != parts[1] {
			t.Error("invalid PKCE")
			http.Error(w, "invalid", 400)
			return
		}
		now := time.Now()
		claims := map[string]any{"iss": issuer, "aud": "panel", "sub": "owner", "nonce": parts[0],
			"exp": now.Add(time.Minute).Unix(), "iat": now.Unix()}
		switch parts[2] {
		case "exp":
			claims["exp"] = now.Add(-time.Minute).Unix()
		case "iss", "aud", "sub", "nonce", "azp":
			claims[parts[2]] = "unrelated"
		}
		data, _ := json.Marshal(claims)
		signing := enc([]byte(`{"alg":"EdDSA","kid":"test"}`)) + "." + enc(data)
		signature := ed25519.Sign(key, []byte(signing))
		if parts[2] == "signature" {
			signature[0] ^= 1
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"access_token": "test", "id_token": signing + "." + enc(signature)})
	})
	configure(t, issuer)
	c := FromEnv("test")
	for _, tc := range []string{"success", "state", "cookie", "error", "exp", "iss", "aud", "sub", "nonce", "azp", "signature", "timeout"} {
		t.Run(tc, func(t *testing.T) {
			rec := httptest.NewRecorder()
			if err := c.Start(rec, httptest.NewRequest("GET", "https://panel.example/sso/login", nil)); err != nil {
				t.Fatal(err)
			}
			target, err := rec.Result().Location()
			if err != nil {
				t.Fatal(err)
			}
			query := target.Query()
			if query.Get("scope") != "openid" || query.Get("response_type") != "code" || query.Get("code_challenge_method") != "S256" ||
				query.Get("state") == "" || query.Get("nonce") == "" || strings.Contains(target.String(), "test-secret") {
				t.Fatal("invalid authorization request")
			}
			cookie := rec.Result().Cookies()[0]
			if !cookie.HttpOnly || !cookie.Secure || cookie.SameSite != http.SameSiteLaxMode {
				t.Fatal("unsafe transient cookie")
			}
			values := url.Values{"state": {query.Get("state")}, "code": {query.Get("nonce") + "." + query.Get("code_challenge") + "." + tc}}
			switch tc {
			case "timeout":
				tx := c.pending[cookie.Value]
				tx.expires = time.Now().Add(-time.Minute)
				c.pending[cookie.Value] = tx
			case "error":
				values.Set("error", "access_denied")
			case "state":
				values.Set("state", "unrelated")
			case "cookie":
				cookie.Value = "unrelated"
			}
			req := httptest.NewRequest("GET", redirect+"?"+values.Encode(), nil)
			req.AddCookie(cookie)
			if err := c.Verify(httptest.NewRecorder(), req); (err == nil) != (tc == "success") {
				t.Fatalf("unexpected verification: %v", err)
			}
			if c.Verify(httptest.NewRecorder(), req) == nil {
				t.Fatal("reused callback")
			}
		})
	}
}
