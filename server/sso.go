package main

import (
	"encoding/json"
	"log"
	"net/http"
	"switchvault/server/internal/sso"
)

// Only the Web administrator is federated. Device pairing and bearer
// authentication stay on the existing /api/v1 routes.
func (v *vault) ssoRoutes(mux *http.ServeMux) {
	client := sso.FromEnv("switch_vault_oidc")
	enabled := func(r *http.Request) bool {
		return client != nil && client.Secure() && client.MatchesHost(r.Host)
	}
	mux.HandleFunc("GET /sso/status", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(M{"enabled": enabled(r)})
	})
	mux.HandleFunc("GET /sso/login", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Referrer-Policy", "no-referrer")
		if !enabled(r) || v.hasAdminSession(r) {
			http.Redirect(w, r, "/", http.StatusSeeOther)
			return
		}
		if err := client.Start(w, r); err != nil {
			http.Redirect(w, r, "/?sso=failed", http.StatusSeeOther)
		}
	})
	mux.HandleFunc("GET /sso/callback", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Referrer-Policy", "no-referrer")
		if !enabled(r) {
			http.NotFound(w, r)
			return
		}
		// Never put authorization codes, provider messages or identity claims
		// into the audit log, redirects or device APIs.
		actor, status, next := "guest", http.StatusUnauthorized, "/?sso=failed"
		if err := client.Verify(w, r); err == nil {
			c := &call{vault: v, r: r, w: w}
			v.mu.Lock()
			err = c.startSession()
			v.mu.Unlock()
			if err == nil {
				actor, status, next = "admin", http.StatusOK, "/"
			} else {
				status = http.StatusInternalServerError
			}
		}
		reqID := id()
		if _, err := v.db.Exec("INSERT INTO audit VALUES(?,?,?,?,?)", now(), actor, "GET /sso/callback", status, reqID); err != nil {
			log.Println("审计落盘失败", reqID)
		}
		http.Redirect(w, r, next, http.StatusSeeOther)
	})
}
