package main

import (
	"bytes"
	"crypto/hmac"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"
)

// No real port or device is used. Never put request bodies or tokens in a test failure.
func submitPair(h http.Handler, code string) *httptest.ResponseRecorder {
	b, e := json.Marshal(M{"code": code, "name": "测试主机"})
	must(e)
	r := httptest.NewRequest("POST", "https://localhost/api/v1/devices/pair", bytes.NewReader(b))
	r.Header.Set("Content-Type", "application/json")
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	return w
}

func requirePairRejection(t *testing.T, h http.Handler, code, reason, text string) {
	t.Helper()
	w := submitPair(h, code)
	response := obj(w)
	if w.Code != 403 || response["code"] != reason || !strings.Contains(fmt.Sprint(response["message"]), text) ||
		response["token"] != nil || response["id"] != nil || response["retryable"] != false ||
		response["requestId"] != w.Header().Get("X-Request-ID") {
		t.Fatalf("配对应被拒绝，期待 %s 和中文提示 %q，实际错误标识 %v，HTTP %d", reason, text, response["code"], w.Code)
	}
}

func TestPairingReasonsAndBoundaries(t *testing.T) {
	v, admin := env(t)
	h := v.handler()
	issue := func() string {
		issued := admin.post("pairing-codes", nil)
		code := issued["code"].(string)
		if len(code) != 6 || strings.Trim(code, "0123456789") != "" || issued["expiresAt"] != stamp(v.expiry) {
			t.Fatal("配对码格式或到期时间不正确")
		}
		return code
	}
	requirePairRejection(t, h, "000000", "code_inactive", "没有有效")
	used := issue()
	first := submitPair(h, used)
	if first.Code != 200 || !validHash.MatchString(fmt.Sprint(obj(first)["token"])) {
		t.Fatal("首次配对失败")
	}
	requirePairRejection(t, h, used, "code_used", "已使用")
	requirePairRejection(t, h, used, "code_used", "失效") // legacy client text
	requirePairRejection(t, h, "not-a-code", "code_inactive", "没有有效")

	expired := issue()
	v.expiry = time.Now() // exact boundary is exclusive
	requirePairRejection(t, h, expired, "code_expired", "已过期")
	replaced := issue()
	locked := issue()
	if replaced == locked {
		t.Fatal("立即重发不应复用旧码")
	}
	for i := 0; i < 6; i++ {
		requirePairRejection(t, h, replaced, "code_replaced", "最新")
	}
	requirePairRejection(t, h, used, "code_used", "已使用")
	requirePairRejection(t, h, expired, "code_expired", "已过期")
	if v.attempts != 0 {
		t.Fatal("失效配对码不应消耗新码尝试次数")
	}

	// Choose a different six-digit code, including the leading-zero case.
	wrong := ""
	for i := 0; i < 10; i++ {
		candidate := fmt.Sprintf("%06d", i)
		if candidate != used && candidate != expired && candidate != replaced && candidate != locked {
			wrong = candidate
			break
		}
	}
	for i := 1; i <= 4; i++ {
		requirePairRejection(t, h, wrong, "code_wrong", "配对码错误")
		if v.attempts != i {
			t.Fatal("未正确累计尝试次数")
		}
	}
	requirePairRejection(t, h, wrong, "code_locked", "5 次")
	requirePairRejection(t, h, locked, "code_locked", "已失效")
	fresh := issue()
	requirePairRejection(t, h, locked, "code_locked", "5 次")
	requirePairRejection(t, h, replaced, "code_replaced", "最新")
	if v.attempts != 0 || submitPair(h, fresh).Code != 200 || v.num("SELECT count(*) FROM devices") != 2 {
		t.Fatal("重发后仍应可配对一次，所有失效码均不得新增设备")
	}
	for _, entry := range admin.list("logs") {
		switch entry["action"] {
		case "POST sessions", "POST pairing-codes", "POST devices/pair": // no request body
		default:
			t.Fatal("配对审计出现非路由内容")
		}
	}
}

func TestPairingPasswordAndRestart(t *testing.T) {
	v, admin := env(t)
	before := admin.post("pairing-codes", nil)["code"].(string)
	newPassword := random(16)
	admin.post("password", M{"password": testPW, "newPassword": newPassword})
	requirePairRejection(t, v.handler(), before, "code_inactive", "没有有效")
	admin.req("POST", "pairing-codes", nil, 401)
	admin.cookie = admin.req("POST", "sessions", M{"password": newPassword}, 200).Result().Cookies()[0].Value
	after := admin.post("pairing-codes", nil)["code"].(string)
	requirePairRejection(t, v.handler(), before, "code_replaced", "最新")
	must(v.db.Close())
	restarted := openVault(v.dir, "127.0.0.1", "")
	defer restarted.db.Close()
	if restarted.active != nil || restarted.key != nil || restarted.retired[0].tag != nil {
		t.Fatal("配对码状态不应持久化")
	}
	requirePairRejection(t, restarted.handler(), after, "code_inactive", "没有有效")
	if restarted.num("SELECT count(*) FROM devices") != 0 {
		t.Fatal("改密或重启后旧码不得授权")
	}
}

func TestPairingConcurrentSingleUse(t *testing.T) {
	v, admin := env(t)
	h := v.handler()
	code := admin.post("pairing-codes", nil)["code"].(string)
	const n = 12
	replies := make(chan *httptest.ResponseRecorder, n)
	var workers sync.WaitGroup
	start := make(chan struct{})
	for range n {
		workers.Add(1)
		go func() { defer workers.Done(); <-start; replies <- submitPair(h, code) }()
	}
	close(start)
	workers.Wait()
	close(replies)
	accepted := 0
	for reply := range replies {
		b := obj(reply)
		switch {
		case reply.Code == 200 && validHash.MatchString(fmt.Sprint(b["token"])):
			accepted++
			if v.num("SELECT count(*) FROM devices WHERE hash=?", digest([]byte(b["token"].(string)))) != 1 {
				t.Fatal("设备令牌未正确存储摘要")
			}
		case reply.Code == 403 && b["code"] == "code_used" && b["token"] == nil:
		default:
			t.Fatalf("并发消费响应异常 HTTP %d", reply.Code)
		}
	}
	if accepted != 1 || v.num("SELECT count(*) FROM devices") != 1 {
		t.Fatal("一次性配对码必须只创建一台设备")
	}
}

func TestPairingFailedDeviceInsert(t *testing.T) {
	v, admin := env(t)
	h := v.handler()
	code := admin.post("pairing-codes", nil)["code"].(string)
	v.exec("CREATE TEMP TRIGGER simulate_write_error BEFORE INSERT ON devices BEGIN SELECT RAISE(ABORT, 'isolated write failure'); END")
	failed := submitPair(h, code)
	if failed.Code != 500 || obj(failed)["token"] != nil || v.num("SELECT count(*) FROM devices") != 0 {
		t.Fatal("持久化失败时不得产生可用设备或令牌")
	}
	v.exec("DROP TRIGGER simulate_write_error")
	if submitPair(h, code).Code != 200 {
		t.Fatal("未完成设备写入时不应误报配对码已使用")
	}
	requirePairRejection(t, h, code, "code_used", "已使用")
}

func TestPairingHistoryIsBounded(t *testing.T) {
	var s, other pairingState
	at := time.Unix(100, 0)
	code := s.issue(at)
	if s.expiry.Sub(at) != 5*time.Minute || len(s.active) != 32 || !hmac.Equal(s.active, s.tag(code)) ||
		hmac.Equal(s.active, other.tag(code)) {
		t.Fatal("配对有效期或进程内校验标记异常")
	}
	s.retire("code_used", at)
	if s.previous(s.tag(code), at) != "code_used" || s.previous(s.tag(code), at.Add(5*time.Minute)) != "" {
		t.Fatal("短期历史应按时停止识别")
	}
	for range len(s.retired) {
		s.issue(at)
		s.retire("code_used", at)
	}
	if s.previous(s.tag(code), at) != "" {
		t.Fatal("历史记录数应受限")
	}
}
