package sso

import (
	"context"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"regexp"
	"strconv"
	"strings"
	"time"
)

var realmName = regexp.MustCompile(`^[A-Za-z0-9_-]{1,64}$`)

// Only one realm on the configured LAN address can use plain HTTP. Vault's
// listener, OAuth callback, transient cookie and admin session stay HTTPS.
func validLANConfig(ip, issuer, callback string) bool {
	addr, err := netip.ParseAddr(ip)
	if err != nil || !addr.Is4() || !addr.IsPrivate() {
		return false
	}
	realm, ok := strings.CutPrefix(issuer, "http://"+ip+"/realms/")
	if !ok || !realmName.MatchString(realm) {
		return false
	}
	redirect, err := url.Parse(callback)
	if err != nil {
		return false
	}
	port, err := strconv.ParseUint(redirect.Port(), 10, 16)
	return err == nil && port > 0 && callback == "https://"+ip+":"+strconv.FormatUint(port, 10)+"/sso/callback"
}

func validLANMetadata(ip string, metadata map[string]any) bool {
	for key, value := range metadata {
		if key == "mtls_endpoint_aliases" {
			aliases, ok := value.(map[string]any)
			if !ok {
				return false
			}
			for _, alias := range aliases {
				raw, _ := alias.(string)
				if endpoint(raw, ip) == nil {
					return false
				}
			}
		}
		if strings.HasSuffix(key, "_endpoint") || key == "check_session_iframe" || key == "jwks_uri" {
			raw, _ := value.(string)
			if endpoint(raw, ip) == nil {
				return false
			}
		}
	}
	return true
}

func providerClient(lanIP string) *http.Client {
	client := &http.Client{
		Timeout:       10 * time.Second,
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}
	if lanIP == "" {
		return client
	}
	// Pin discovery, token and JWKS requests. No DNS or HTTP_PROXY in LAN mode.
	address := net.JoinHostPort(lanIP, "80")
	dialer := &net.Dialer{Timeout: 10 * time.Second}
	client.Transport = &http.Transport{
		IdleConnTimeout: 30 * time.Second,
		DialContext: func(ctx context.Context, network, addr string) (net.Conn, error) {
			if addr != address {
				return nil, errLogin
			}
			return dialer.DialContext(ctx, network, address)
		},
	}
	return client
}
