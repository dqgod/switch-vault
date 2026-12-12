package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"fmt"
	"math/big"
	"net"
	"net/http"
	"os"
	"runtime"
	"strings"
	"time"
	"unicode/utf8"

	"golang.org/x/crypto/argon2"
)

const sessionCookie = "__Host-switchvault"
const minPasswordChars = 8

func validAdminPassword(password string) bool {
	return utf8.RuneCountInString(password) >= minPasswordChars && len(password) <= 512
}

const (
	pairingLifetime    = 5 * time.Minute
	maxPairingAttempts = 5
)

// Protected by vault.mu. Only the issuer's response contains a plaintext
// code. A per-process HMAC prevents brute-forcing a copied six-digit hash.
// Retired tags are for diagnostics only and cannot authorize a device.
type pairingState struct {
	key, active []byte
	expiry      time.Time
	attempts    int
	retired     [32]struct {
		tag    []byte
		reason string
		until  time.Time
	}
	next int
}

func (s *pairingState) tag(code string) []byte {
	if s.key == nil {
		s.key = make([]byte, 32)
		_, e := rand.Read(s.key)
		must(e)
	}
	mac := hmac.New(sha256.New, s.key)
	mac.Write([]byte(code))
	return mac.Sum(nil)
}

func (s *pairingState) retire(reason string, at time.Time) {
	if s.active == nil {
		return
	}
	if !at.Before(s.expiry) {
		reason = "code_expired"
	}
	old := &s.retired[s.next]
	old.tag, old.reason, old.until = s.active, reason, at.Add(pairingLifetime)
	s.next = (s.next + 1) % len(s.retired)
	s.active = nil
	s.attempts = 0
}

func (s *pairingState) previous(tag []byte, at time.Time) string {
	for i := range s.retired {
		old := &s.retired[i]
		if at.Before(old.until) && hmac.Equal(tag, old.tag) {
			return old.reason
		}
	}
	return ""
}

func (s *pairingState) issue(at time.Time) string {
	s.retire("code_replaced", at)
	for {
		n, e := rand.Int(rand.Reader, big.NewInt(1_000_000))
		must(e)
		code := fmt.Sprintf("%06d", n.Int64())
		tag := s.tag(code)
		if s.previous(tag, at) != "" {
			continue
		}
		s.active, s.expiry, s.attempts = tag, at.Add(pairingLifetime), 0
		return code
	}
}

func (s *pairingState) requirePairingCode(code string, at time.Time) {
	if s.active != nil && !at.Before(s.expiry) {
		s.retire("code_expired", at)
	}
	tag := s.tag(code)
	if s.active != nil && hmac.Equal(s.active, tag) {
		return
	}
	// A previous screen may still show an old code. It cannot consume any
	// guesses from a different, newly issued challenge.
	reason := s.previous(tag, at)
	if reason == "code_inactive" && s.active != nil {
		reason = "code_replaced"
	}
	if reason == "" && s.active != nil {
		s.attempts++
		if s.attempts < maxPairingAttempts {
			fail(403, "code_wrong", "配对码错误，请核对网页上的 6 位数字")
		}
		reason = "code_locked"
		s.retire(reason, at)
	}
	switch reason {
	case "code_used":
		fail(403, reason, "配对码已使用，现已失效。请在网页重新生成")
	case "code_expired":
		fail(403, reason, "配对码已过期，请在网页重新生成")
	case "code_locked":
		fail(403, reason, "已连续输错 5 次，配对码已失效。请在网页重新生成")
	case "code_replaced":
		fail(403, reason, "配对码已更新，请使用网页上最新的配对码")
	default:
		fail(403, "code_inactive", "当前没有有效的配对码，请在网页的「设备与玩家」中生成")
	}
}

func passwordHash(password, salt string) string {
	return fmt.Sprintf("%x", argon2.IDKey([]byte(password), []byte(salt), 3, 64*1024, 2, 32))
}
func equal(a, b string) bool { return subtle.ConstantTimeCompare([]byte(a), []byte(b)) == 1 }
func (c *call) authenticate() {
	if h := c.r.Header.Get("Authorization"); h != "" {
		key, ok := strings.CutPrefix(h, "Bearer ")
		if ok && validHash.MatchString(key) {
			row := c.one("SELECT id,revoked,lastSeen FROM devices WHERE hash=?", digest([]byte(key)))
			if row != nil {
				if row["revoked"] != false {
					fail(401, "revoked", "设备授权已撤销，请重新配对")
				}
				c.actor = row["id"].(string)
				if row["lastSeen"].(string) < stamp(time.Now().Add(-30*time.Second)) {
					c.exec("UPDATE devices SET lastSeen=? WHERE id=?", now(), c.actor)
				}
				return
			}
		}
	} else if c.vault.hasAdminSession(c.r) {
		c.actor = "admin"
		return
	}
	fail(401, "unauthorized", "登录状态已失效，请重新登录或配对")
}
func (v *vault) hasAdminSession(r *http.Request) bool {
	ck, err := r.Cookie(sessionCookie)
	return err == nil && validHash.MatchString(ck.Value) &&
		v.one("SELECT hash FROM sessions WHERE hash=? AND expires>?", digest([]byte(ck.Value)), time.Now().Unix()) != nil
}

// Both login methods issue the same local session under vault.mu.
func (c *call) startSession() error {
	const lifetime = 12 * time.Hour
	token := random(32)
	if _, err := c.db.Exec("INSERT INTO sessions VALUES(?,?)", digest([]byte(token)), time.Now().Add(lifetime).Unix()); err != nil {
		return err
	}
	c.setCookie(token, int(lifetime/time.Second))
	return nil
}

func (c *call) password(change bool) any {
	var b struct{ Password, NewPassword string }
	decode(c.r, &b)
	ip, _, _ := net.SplitHostPort(c.r.RemoteAddr)
	c.mu.Lock()
	defer c.mu.Unlock()
	t := time.Now()
	attempts := c.logins[ip]
	for len(attempts) > 0 && t.Sub(attempts[0]) > time.Minute {
		attempts = attempts[1:]
	}
	if len(attempts) >= 6 {
		fail(429, "rate_limit", "尝试过多，请稍后再试")
	}
	row := c.one("SELECT salt,hash FROM settings")
	if len(b.Password) > 512 || !equal(passwordHash(b.Password, row["salt"].(string)), row["hash"].(string)) {
		c.logins[ip] = append(attempts, t)
		fail(401, "bad_password", "管理员密码不正确")
	}
	delete(c.logins, ip)
	c.actor = "admin"
	if change {
		check(validAdminPassword(b.NewPassword), fmt.Sprintf("新密码至少 %d 个字符，最多 512 字节", minPasswordChars))
		salt := id()
		hash := passwordHash(b.NewPassword, salt)
		tx, e := c.db.Begin()
		must(e)
		defer tx.Rollback()
		_, e = tx.Exec("UPDATE settings SET salt=?,hash=?", salt, hash)
		must(e)
		_, e = tx.Exec("DELETE FROM sessions")
		must(e)
		must(tx.Commit())
		c.retire("code_inactive", time.Now())
		c.setCookie("", -1)
	} else {
		must(c.startSession())
	}
	return M{"ok": true}
}
func (c *call) setCookie(s string, age int) {
	http.SetCookie(c.w, &http.Cookie{Name: sessionCookie, Value: s, MaxAge: age, Path: "/", HttpOnly: true, Secure: true, SameSite: http.SameSiteStrictMode})
}
func (v *vault) reserved() int64 {
	return v.num("SELECT coalesce(sum(size-offset),0) FROM uploads WHERE status IN ('active','paused','checking','failed')")
}
func (c *call) settings() M {
	m := c.one("SELECT name,reserveBytes,backupDays FROM settings")
	m["totalBytes"], m["freeBytes"] = capacity(c.dir)
	m["reservedBytes"] = c.reserved()
	m["gameBytes"] = c.num("SELECT coalesce(sum(size),0) FROM games")
	m["saveBytes"] = c.num("SELECT coalesce(sum(size),0) FROM saves WHERE purged=0")
	m["uploadBytes"] = c.num("SELECT coalesce(sum(offset),0) FROM uploads WHERE status NOT IN ('done','canceled')")
	m["dataDir"] = c.dir
	m["lastBackupAt"] = ""
	if b, e := os.ReadFile(c.path("last-backup.txt")); e == nil {
		if x, e := time.Parse(time.RFC3339, strings.TrimSpace(string(b))); e == nil {
			m["lastBackupAt"] = stamp(x)
		}
	}
	m["fingerprint"] = c.fp
	m["version"] = version
	m["os"] = runtime.GOOS
	return m
}
func (v *vault) authRoutes(m *http.ServeMux) {
	v.route(m, "GET", "health", "public", func(c *call) any { return M{"protocol": 1, "version": version, "fingerprint": v.fp} })
	v.route(m, "POST", "sessions", "public", func(c *call) any { return c.password(false) })
	v.route(m, "POST", "password", "admin", func(c *call) any { return c.password(true) })
	v.route(m, "DELETE", "sessions/current", "admin", func(c *call) any {
		ck, _ := c.r.Cookie(sessionCookie)
		v.exec("DELETE FROM sessions WHERE hash=?", digest([]byte(ck.Value)))
		c.setCookie("", -1)
		return M{"ok": true}
	})
	v.route(m, "GET", "settings", "admin", func(c *call) any { return c.settings() })
	v.route(m, "PATCH", "settings", "admin", func(c *call) any {
		var b struct {
			Name         string
			ReserveBytes int64
			BackupDays   int
		}
		decode(c.r, &b)
		check(b.ReserveBytes >= 0 && b.ReserveBytes <= 1<<40 && b.BackupDays >= 1 && b.BackupDays <= 365, "存档预留或备份提醒间隔不正确")
		v.exec("UPDATE settings SET name=?,reserveBytes=?,backupDays=?", clean(b.Name, 60), b.ReserveBytes, b.BackupDays)
		return c.settings()
	})
	v.route(m, "GET", "logs", "admin", func(c *call) any { return c.logs() })
	v.route(m, "POST", "pairing-codes", "admin", func(c *call) any {
		v.mu.Lock()
		defer v.mu.Unlock()
		// Recheck the session under the password-change lock.
		c.authenticate()
		code := v.issue(time.Now())
		return M{"code": code, "expiresAt": stamp(v.expiry)}
	})
	v.route(m, "POST", "devices/pair", "pair", func(c *call) any {
		var b struct{ Code, Name string }
		decode(c.r, &b)
		name := clean(b.Name, 60)
		v.mu.Lock()
		defer v.mu.Unlock()
		at := time.Now()
		v.requirePairingCode(b.Code, at)
		token := random(32)
		device := id()
		v.exec("INSERT INTO devices(id,name,hash,lastSeen) VALUES(?,?,?,?)", device, name, digest([]byte(token)), now())
		c.actor = device
		v.retire("code_used", at)
		return M{"id": device, "name": name, "token": token}
	})
	v.route(m, "GET", "devices", "admin", func(c *call) any { return v.rows("SELECT id,name,revoked,lastSeen FROM devices ORDER BY rowid DESC") })
	v.route(m, "DELETE", "devices/{id}", "admin", func(c *call) any {
		v.mu.Lock()
		defer v.mu.Unlock()
		need(v.exec("UPDATE devices SET revoked=1 WHERE id=?", c.obj()) > 0)
		return M{"ok": true}
	})
	for _, table := range []string{"devices", "profiles"} {
		v.route(m, "PATCH", table+"/{id}", "admin", func(c *call) any {
			var b struct{ Name string }
			decode(c.r, &b)
			need(v.exec("UPDATE "+table+" SET name=? WHERE id=?", clean(b.Name, 60), c.obj()) > 0)
			return M{"ok": true}
		})
	}
	v.route(m, "GET", "profiles", "both", func(c *call) any {
		a := v.rows("SELECT * FROM profiles WHERE ?='admin' OR id IN (SELECT profileId FROM grants WHERE deviceId=?) ORDER BY rowid", c.actor, c.actor)
		for _, p := range a {
			ids := []string{}
			if c.admin() {
				for _, d := range v.rows("SELECT deviceId FROM grants WHERE profileId=?", p["id"]) {
					ids = append(ids, d["deviceId"].(string))
				}
			}
			p["deviceIds"] = ids
		}
		return a
	})
	v.route(m, "POST", "profiles", "both", func(c *call) any {
		var b struct{ Name string }
		decode(c.r, &b)
		name := clean(b.Name, 60)
		p := id()
		tx, e := v.db.Begin()
		must(e)
		defer tx.Rollback()
		_, e = tx.Exec("INSERT INTO profiles VALUES(?,?)", p, name)
		must(e)
		if !c.admin() {
			_, e = tx.Exec("INSERT INTO grants VALUES(?,?)", p, c.actor)
			must(e)
		}
		must(tx.Commit())
		return M{"id": p, "name": name}
	})
	for _, op := range []string{"PUT", "DELETE"} {
		v.route(m, op, "profiles/{id}/devices/{deviceId}", "admin", func(c *call) any {
			p, d := c.obj(), c.r.PathValue("deviceId")
			v.mu.Lock()
			defer v.mu.Unlock()
			if op == "DELETE" {
				v.exec("DELETE FROM grants WHERE profileId=? AND deviceId=?", p, d)
			} else {
				need(v.one("SELECT 1 FROM profiles,devices WHERE profiles.id=? AND devices.id=? AND revoked=0", p, d) != nil)
				v.exec("INSERT OR IGNORE INTO grants VALUES(?,?)", p, d)
			}
			return M{"ok": true}
		})
	}
	v.route(m, "GET", "bindings", "device", func(c *call) any { return v.rows("SELECT userId,profileId FROM bindings WHERE deviceId=?", c.actor) })
	v.route(m, "PUT", "bindings", "device", func(c *call) any {
		var b struct{ ProfileID, UserID string }
		decode(c.r, &b)
		check(validHash.MatchString(b.UserID), "用户标识不正确")
		v.mu.Lock()
		defer v.mu.Unlock()
		permit(v.one("SELECT 1 FROM grants WHERE profileId=? AND deviceId=?", b.ProfileID, c.actor) != nil)
		conflict(v.one("SELECT 1 FROM bindings WHERE profileId=? AND deviceId=? AND userId<>?", b.ProfileID, c.actor, b.UserID) == nil, "档案已绑定本机其他用户")
		v.exec("INSERT INTO bindings VALUES(?,?,?) ON CONFLICT(deviceId,userId) DO UPDATE SET profileId=excluded.profileId", b.ProfileID, b.UserID, c.actor)
		return M{"ok": true}
	})
}
