// Package sso verifies a single configured OIDC identity. Applications own
// their local sessions and never need to store the provider's tokens.
package sso

import (
	"errors"
	"net/http"
	"net/url"
	"os"
	"strings"
	"sync"
	"time"

	"github.com/coreos/go-oidc/v3/oidc"
	"golang.org/x/oauth2"
)

const lifetime = 5 * time.Minute

var errLogin = errors.New("OIDC login failed")

type transaction struct {
	state, nonce, verifier string
	expires                time.Time
}

type Client struct {
	issuer, subject, cookieName string
	lanIP                       string
	httpClient                  *http.Client
	callback                    *url.URL
	oauth                       oauth2.Config

	mu       sync.Mutex
	verifier *oidc.IDTokenVerifier
	pending  map[string]transaction
}

// FromEnv is local only. Disabled or invalid configurations do not affect startup.
func FromEnv(cookieName string) *Client {
	issuer, callback := os.Getenv("SSO_ISSUER"), os.Getenv("SSO_REDIRECT_URI")
	id, secret, subject := os.Getenv("SSO_CLIENT_ID"), os.Getenv("SSO_CLIENT_SECRET"), os.Getenv("SSO_SUBJECT")
	for _, v := range []string{id, secret, subject} {
		if strings.TrimSpace(v) == "" {
			return nil
		}
	}
	lanIP := os.Getenv("SSO_LAN_HTTP_IP")
	if lanIP != "" && !validLANConfig(lanIP, issuer, callback) {
		return nil
	}
	iss, redirect := endpoint(issuer, lanIP), endpoint(callback, "")
	if iss == nil || redirect == nil || iss.RawQuery != "" || redirect.RawQuery != "" ||
		iss.ForceQuery || redirect.ForceQuery || redirect.EscapedPath() != "/sso/callback" {
		return nil
	}
	if redirect.Scheme == "https" {
		cookieName = "__Host-" + cookieName
	}
	return &Client{
		issuer: issuer, subject: subject, cookieName: cookieName, callback: redirect,
		lanIP: lanIP, httpClient: providerClient(lanIP),
		oauth:   oauth2.Config{ClientID: id, ClientSecret: secret, RedirectURL: callback, Scopes: []string{oidc.ScopeOpenID}},
		pending: make(map[string]transaction),
	}
}

func endpoint(raw, lanIP string) *url.URL {
	u, err := url.Parse(raw)
	if err != nil || u.Hostname() == "" || u.User != nil || strings.ContainsAny(raw, "#\\") {
		return nil
	}
	if lanIP != "" {
		if u.Scheme != "http" || u.Host != lanIP {
			return nil
		}
		return u
	}
	if u.Scheme == "https" || u.Scheme == "http" && (u.Hostname() == "localhost" || u.Hostname() == "127.0.0.1") {
		return u
	}
	return nil
}

func (c *Client) Secure() bool { return c != nil && c.callback.Scheme == "https" }
func (c *Client) MatchesHost(host string) bool {
	return c != nil && strings.EqualFold(c.callback.Host, host)
}

func (c *Client) cookie(value string, maxAge int) *http.Cookie {
	return &http.Cookie{Name: c.cookieName, Value: value, Path: "/", Secure: c.Secure(),
		HttpOnly: true, SameSite: http.SameSiteLaxMode, MaxAge: maxAge}
}

// discover runs under mu on the first login and can retry after outages.
func (c *Client) discover(r *http.Request) error {
	if c.verifier != nil {
		return nil
	}
	p, err := oidc.NewProvider(oidc.ClientContext(r.Context(), c.httpClient), c.issuer)
	if err != nil {
		return errLogin
	}
	var metadata map[string]any
	if p.Claims(&metadata) != nil || c.lanIP != "" && !validLANMetadata(c.lanIP, metadata) {
		return errLogin
	}
	keys, _ := metadata["jwks_uri"].(string)
	for _, raw := range []string{p.Endpoint().AuthURL, p.Endpoint().TokenURL, keys} {
		u := endpoint(raw, c.lanIP)
		if u == nil || u.Scheme != "https" && strings.HasPrefix(c.issuer, "https:") {
			return errLogin
		}
	}
	c.oauth.Endpoint = p.Endpoint()
	c.oauth.Endpoint.AuthStyle = oauth2.AuthStyleInHeader
	c.verifier = p.Verifier(&oidc.Config{ClientID: c.oauth.ClientID})
	return nil
}

// Start binds one short-lived authorization to the initiating browser.
func (c *Client) Start(w http.ResponseWriter, r *http.Request) error {
	if r.Method != http.MethodGet || !c.MatchesHost(r.Host) {
		return errLogin
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if err := c.discover(r); err != nil {
		return err
	}
	now := time.Now()
	for key, tx := range c.pending {
		if !now.Before(tx.expires) {
			delete(c.pending, key)
		}
	}
	if previous, err := r.Cookie(c.cookieName); err == nil {
		delete(c.pending, previous.Value)
	}
	if len(c.pending) >= 512 {
		return errLogin
	}
	key := oauth2.GenerateVerifier()
	tx := transaction{state: oauth2.GenerateVerifier(), nonce: oauth2.GenerateVerifier(),
		verifier: oauth2.GenerateVerifier(), expires: now.Add(lifetime)}
	c.pending[key] = tx
	http.SetCookie(w, c.cookie(key, int(lifetime.Seconds())))
	target := c.oauth.AuthCodeURL(tx.state, oidc.Nonce(tx.nonce), oauth2.S256ChallengeOption(tx.verifier))
	w.Header().Set("Referrer-Policy", "no-referrer")
	w.Header().Set("Cache-Control", "no-store")
	http.Redirect(w, r, target, http.StatusSeeOther)
	return nil
}

// Verify consumes the transaction before exchanging the code. Errors contain
// no provider responses, authorization codes, or personally identifying data.
func (c *Client) Verify(w http.ResponseWriter, r *http.Request) error {
	if r.Method != http.MethodGet || !c.MatchesHost(r.Host) {
		return errLogin
	}
	w.Header().Set("Referrer-Policy", "no-referrer")
	w.Header().Set("Cache-Control", "no-store")
	cookie, err := r.Cookie(c.cookieName)
	if err != nil {
		return errLogin
	}
	q, err := url.ParseQuery(r.URL.RawQuery)
	if err != nil || len(q["state"]) != 1 {
		return errLogin
	}
	c.mu.Lock()
	tx, ok := c.pending[cookie.Value]
	if !ok || tx.state != q.Get("state") {
		c.mu.Unlock()
		return errLogin
	}
	delete(c.pending, cookie.Value)
	c.mu.Unlock()
	http.SetCookie(w, c.cookie("", -1))
	if !time.Now().Before(tx.expires) || q.Has("error") || len(q["code"]) != 1 || q.Get("code") == "" ||
		q.Has("iss") && (len(q["iss"]) != 1 || q.Get("iss") != c.issuer) {
		return errLogin
	}
	ctx := oidc.ClientContext(r.Context(), c.httpClient)
	token, err := c.oauth.Exchange(ctx, q.Get("code"), oauth2.VerifierOption(tx.verifier))
	if err != nil {
		return errLogin
	}
	raw, _ := token.Extra("id_token").(string)
	id, err := c.verifier.Verify(ctx, raw)
	if err != nil || id.Nonce != tx.nonce || id.Subject != c.subject ||
		id.IssuedAt.IsZero() || id.IssuedAt.After(time.Now().Add(time.Minute)) {
		return errLogin
	}
	var claims struct {
		Party string `json:"azp"`
	}
	if id.Claims(&claims) != nil || (len(id.Audience) > 1 || claims.Party != "") && claims.Party != c.oauth.ClientID {
		return errLogin
	}
	return nil
}
