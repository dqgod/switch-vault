package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type agent struct {
	v             *vault
	cookie, token string
}

const testPW = "Isolated-Test-Fixture-Only"
const tid = "010000000000F000"

func env(t *testing.T) (*vault, *agent) {
	t.Helper()
	v := openVault(t.TempDir(), "127.0.0.1", testPW)
	t.Cleanup(func() { v.db.Close() })
	a := &agent{v: v}
	a.login()
	return v, a
}
func (a *agent) req(method, path string, body any, status int, headers ...string) *httptest.ResponseRecorder {
	var data []byte
	if b, ok := body.([]byte); ok {
		data = b
	} else if body != nil {
		data, _ = json.Marshal(body)
	}
	r := httptest.NewRequest(method, "https://localhost/api/v1/"+path, bytes.NewReader(data))
	r.Header.Set("Origin", "https://localhost")
	if a.cookie != "" {
		r.AddCookie(&http.Cookie{Name: sessionCookie, Value: a.cookie})
	}
	if a.token != "" {
		r.Header.Set("Authorization", "Bearer "+a.token)
	}
	for i := 0; i < len(headers); i += 2 {
		r.Header.Set(headers[i], headers[i+1])
	}
	w := httptest.NewRecorder()
	a.v.handler().ServeHTTP(w, r)
	if status != w.Code {
		panic(fmt.Sprintf("%s %s status %d need %d %s", method, path, w.Code, status, w.Body.String()))
	}
	return w
}
func (a *agent) login() {
	w := a.req("POST", "sessions", M{"password": testPW}, 200)
	cookie := w.Result().Cookies()[0]
	if !cookie.HttpOnly || !cookie.Secure || cookie.SameSite != http.SameSiteStrictMode {
		panic("session attributes")
	}
	a.cookie = cookie.Value
}
func obj(w *httptest.ResponseRecorder) M {
	m := M{}
	must(json.Unmarshal(w.Body.Bytes(), &m))
	return m
}
func (a *agent) post(p string, b any) M { return obj(a.req("POST", p, b, 200)) }
func (a *agent) pair() (*agent, string) {
	g := &agent{v: a.v}
	b := M{"name": "客厅", "code": a.post("pairing-codes", nil)["code"]}
	reply := g.post("devices/pair", b)
	g.req("POST", "devices/pair", b, 403)
	g.token = reply["token"].(string)
	return g, reply["id"].(string)
}
func (a *agent) list(path string) []M {
	var result []M
	must(json.Unmarshal(a.req("GET", path, nil, 200).Body.Bytes(), &result))
	return result
}
func fixture() []byte {
	data, e := os.ReadFile("../docs/fixtures/save-v1-test.zip")
	must(e)
	return data
}
func form(file []byte, fields map[string]string) ([]byte, string) {
	var b bytes.Buffer
	w := multipart.NewWriter(&b)
	for k, val := range fields {
		must(w.WriteField(k, val))
	}
	f, e := w.CreateFormFile("file", "save.zip")
	must(e)
	_, e = f.Write(file)
	must(e)
	must(w.Close())
	return b.Bytes(), w.FormDataContentType()
}
func (a *agent) backup(p, u, note, key string, protect bool, status int) M {
	b, h := form(fixture(), map[string]string{"profileId": p, "userId": u, "titleId": tid, "title": "测试", "note": note, "protected": fmt.Sprint(protect)})
	return obj(a.req("POST", "saves", b, status, "Idempotency-Key", key, "Content-Type", h))
}
func TestM002PersistenceAndTrash(t *testing.T) {
	v, a := env(t)
	p := a.post("profiles", M{"name": "小林"})["id"]
	var first string
	for i := 1; i <= 2; i++ {
		b, h := form(fixture(), nil)
		preview := obj(a.req("POST", "save-previews", b, 200, "Content-Type", h))
		op := id()
		x := obj(a.req("POST", "save-previews/"+preview["id"].(string)+"/commit", M{"profileId": p, "titleId": tid, "note": "存档测试"}, 200, "Idempotency-Key", op))
		if i == 1 {
			first = "saves/" + x["id"].(string)
		}
		if x["version"] != float64(i) || x["available"] != true || x["archiveSha256"] != digest(fixture()) {
			t.Fatal(x)
		}
	}
	must(v.db.Close())
	a.v = openVault(v.dir, "127.0.0.1", "")
	defer a.v.db.Close()
	a.v.reconcile()
	a.login()
	if !bytes.Equal(a.req("GET", first+"/archive", nil, 200).Body.Bytes(), fixture()) {
		t.Fatal("内容不同")
	}
	a.req("PATCH", first, M{"favorite": true}, 200)
	a.req("DELETE", first, nil, 409)
	a.req("PATCH", first, M{"favorite": false, "note": "新备注"}, 200)
	a.req("DELETE", first, nil, 200)
	a.req("GET", first+"/archive", nil, 404)
	a.post(first+"/recover", nil)
	x := a.list("saves")[1]
	if x["version"] != float64(1) || x["note"] != "新备注" {
		t.Fatal(x)
	}
	a.req("DELETE", first, nil, 200)
	a.v.exec("UPDATE saves SET deletedAt=1 WHERE version=1")
	a.v.cleanup()
	a.req("POST", first+"/recover", nil, 404)
	if len(a.list("saves")) != 1 {
		t.Fatal("误删其他版本")
	}
	a.v.verifyAll()
}
func TestProfilesConcurrentBackupsAndRevocation(t *testing.T) {
	v, a := env(t)
	d1, _ := a.pair()
	d2, i2 := a.pair()
	u := random(32)
	u2 := random(32)
	p := d1.post("profiles", M{"name": "同名"})["id"].(string)
	p2 := d1.post("profiles", M{"name": "同名"})["id"].(string)
	bind := func(d *agent, uid, pid string, status int) {
		d.req("PUT", "bindings", M{"profileId": pid, "userId": uid}, status)
	}
	bind(d1, u, p, 200)
	bind(d1, u2, p, 409)
	bind(d1, u2, p2, 200)
	bind(d2, u, p, 403)
	op := id()
	x := d1.backup(p, u, "进城前", op, false, 200)
	if d1.backup(p, u, "进城前", op, false, 200)["id"] != x["id"] {
		t.Fatal("幂等失败")
	}
	d1.backup(p, u, "进城后", op, false, 409)
	d1.backup(p, u2, "串档", id(), false, 403)
	d1.backup(p2, u2, "单独版本", id(), false, 200)
	a.req("PATCH", "profiles/"+p2, M{"name": "已改名"}, 200)
	if len(d2.list("saves")) != 0 {
		t.Fatal("越权")
	}
	path := "saves/" + x["id"].(string) + "/archive"
	d2.req("GET", path, nil, 403)
	grant := "profiles/" + p + "/devices/" + i2
	a.req("PUT", grant, nil, 200)
	bind(d2, u, p, 200)
	d2.req("GET", path, nil, 200)
	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() { defer wg.Done(); []*agent{d1, d2}[i%2].backup(p, u, fmt.Sprint(i), id(), false, 200) }()
	}
	wg.Wait()
	list := d2.list("saves")
	if len(list) != 9 {
		t.Fatal(len(list))
	}
	for k, x := range list {
		if x["version"] != float64(9-k) {
			t.Fatal(list)
		}
	}
	a.req("DELETE", grant, nil, 200)
	d2.req("GET", path, nil, 403)
	a.req("PUT", grant, nil, 200)
	if len(d2.list("bindings")) != 0 {
		t.Fatal("旧绑定不应自动恢复")
	}
	a.req("DELETE", "devices/"+i2, nil, 200)
	d2.req("GET", path, nil, 401)
	d2.req("GET", "games", nil, 401)
	d1.req("GET", path, nil, 200)
	rp := d1.backup(p, u, "保护", id(), true, 200)["id"].(string)
	d1.backup(p, u, "后续", id(), false, 200)
	a.req("DELETE", "saves/"+rp, nil, 409)
	rp2 := d1.backup(p, u, "撤销前保护", id(), true, 200)["id"]
	d1.req("POST", "saves/"+rp+"/release", M{"replacementId": rp2, "userId": u}, 200)
	a.req("DELETE", "saves/"+rp, nil, 200)
	a.req("DELETE", "saves/"+rp2.(string), nil, 409)
	v.verifyAll()
}
func TestAdminPasswordMinimum(t *testing.T) {
	v, admin := env(t)
	for _, short := range []string{"1234567", "七个中文字符呀", strings.Repeat("a", 513)} {
		admin.req("POST", "password", M{"password": testPW, "newPassword": short}, 400)
	}
	const eightDigits = "01234567"
	admin.req("POST", "password", M{"password": testPW, "newPassword": eightDigits}, 200)
	admin.req("GET", "settings", nil, 401)
	guest := &agent{v: v}
	guest.req("POST", "sessions", M{"password": testPW}, 401)
	guest.req("POST", "sessions", M{"password": eightDigits}, 200)
}

func TestAuthPrivacy(t *testing.T) {
	v, a := env(t)
	guest := &agent{v: v}
	guest.req("POST", "sessions", M{"password": testPW}, 403, "Origin", "https://other.example")
	a.req("POST", "profiles", M{"name": "unauthorized"}, 403, "Origin", "")
	code := a.post("pairing-codes", nil)["code"]
	for i := 0; i < 5; i++ {
		guest.req("POST", "devices/pair", M{"code": "wrong", "name": "主机"}, 403)
	}
	guest.req("POST", "devices/pair", M{"code": code, "name": "主机"}, 403)
	code = a.post("pairing-codes", nil)["code"]
	v.expiry = time.Now().Add(-time.Minute)
	guest.req("POST", "devices/pair", M{"code": code, "name": "主机"}, 403)
	d, _ := a.pair()
	d.req("GET", "logs", nil, 403)
	d.req("POST", "uploads", nil, 403)
	second := &agent{v: v}
	second.login()
	a.req("DELETE", "sessions/current", nil, 200)
	for _, p := range []string{"games", "saves", "tasks", "settings", "uploads/" + id()} {
		for _, x := range []*agent{guest, a} {
			x.req("GET", p, nil, 401)
		}
	}
	logs := second.req("GET", "logs", nil, 200).Body.String()
	for _, secret := range []string{testPW, d.token, a.cookie, second.cookie, "wrong"} {
		if strings.Contains(logs, secret) {
			t.Fatal("日志泄漏")
		}
	}
	second.post("password", M{"password": testPW, "newPassword": random(16)})
	second.req("GET", "settings", nil, 401)
	d.req("GET", "games", nil, 200)
	for i := 0; i < 6; i++ {
		guest.req("POST", "sessions", M{"password": "wrong"}, 401)
	}
	guest.req("POST", "sessions", M{"password": "wrong"}, 429)
}
func sampleNSP() []byte {
	// 仅验证 PFS0 与清单处理，NCA 字节为合成填充，不含游戏数据。
	files := [][]byte{}
	names := []string{}
	info := "<ContentMeta><Type>Application</Type><Id>0x010000000000F000</Id><Version>5</Version>"
	for i, k := range []string{"Meta", "Program", "Control"} {
		b := bytes.Repeat([]byte{byte(i)}, 4096)
		hash := digest(b)
		name := hash[:32] + ".nca"
		if i == 0 {
			name = hash[:32] + ".cnmt.nca"
		}
		files = append(files, b)
		names = append(names, name)
		info += fmt.Sprintf("<Content><Id>%s</Id><Type>%s</Type><Size>%d</Size><Hash>%s</Hash></Content>", hash[:32], k, len(b), hash)
	}
	files = append(files, []byte(info+"</ContentMeta>"))
	names = append(names, "test.cnmt.xml")
	var b, table, text, body bytes.Buffer
	for i, f := range files {
		must(binary.Write(&table, binary.LittleEndian, []uint64{uint64(body.Len()), uint64(len(f)), uint64(text.Len())}))
		text.WriteString(names[i] + "\x00")
		body.Write(f)
	}
	b.WriteString("PFS0")
	must(binary.Write(&b, binary.LittleEndian, []uint32{uint32(len(files)), uint32(text.Len()), 0}))
	io.Copy(&b, &table)
	io.Copy(&b, &text)
	io.Copy(&b, &body)
	return b.Bytes()
}
func TestTransferAndPublishing(t *testing.T) {
	v, a := env(t)
	device, _ := a.pair()
	raw := sampleNSP()
	initial := M{"name": "test.nsp", "size": len(raw), "sha256": digest(raw)}
	u := "uploads/" + a.post("uploads", initial)["id"].(string)
	path := v.path(u)
	device.req("HEAD", u, nil, 403)
	a.req("PATCH", u, raw[:3000], 200, "Upload-Offset", "0")
	a.req("PATCH", u, raw[:3000], 409, "Upload-Offset", "0")
	f, e := os.OpenFile(path, os.O_APPEND|os.O_WRONLY, 0600)
	must(e)
	_, e = f.Write([]byte("unconfirmed"))
	must(e)
	must(f.Close())
	v.reconcile()
	if a.req("HEAD", u, nil, 200).Header().Get("Upload-Offset") != "3000" {
		t.Fatal("offset")
	}
	bad := bytes.Clone(raw[3000:])
	bad[0]++
	a.req("PATCH", u, bad, 200, "Upload-Offset", "3000")
	a.req("POST", u+"/complete", nil, 422)
	if len(a.list("games")) != 0 {
		t.Fatal("损坏文件已入库")
	}
	a.post(u+"/retry", nil)
	a.req("PATCH", u, raw, 200, "Upload-Offset", "0")
	g := a.post(u+"/complete", nil)
	if g["verified"] != true || g["published"] != false {
		t.Fatal(g)
	}
	if a.post(u+"/complete", nil)["id"] != g["id"] || len(a.list("games")) != 1 {
		t.Fatal("重复完成")
	}
	game := "games/" + g["id"].(string)
	device.req("GET", game+"/content", nil, 403)
	a.req("PATCH", game, M{"published": true, "titleId": "0100000000100000"}, 409)
	a.req("PATCH", game, M{"published": true}, 200)
	if len(device.list("games")) != 1 {
		t.Fatal("未上架")
	}
	w := device.req("GET", game+"/content", nil, 206, "Range", "bytes=3000-3300", "If-Range", `"`+digest(raw)+`"`)
	if !bytes.Equal(w.Body.Bytes(), raw[3000:3301]) {
		t.Fatal("范围错误")
	}
	if v.num("SELECT status FROM audit WHERE requestId=?", w.Header().Get("X-Request-ID")) != 206 {
		t.Fatal("应记录实际 HTTP 206 状态")
	}
	a.req("PATCH", game, M{"published": false}, 200)
	device.req("GET", game+"/content", nil, 403, "Range", "bytes=3000-")
	initial["sha256"] = random(32)
	u = "uploads/" + a.post("uploads", initial)["id"].(string)
	a.req("DELETE", u, nil, 200)
	if _, e := os.Stat(v.path(u)); !os.IsNotExist(e) {
		t.Fatal("未清理")
	}
	initial["sha256"] = random(32)
	u = "uploads/" + a.post("uploads", initial)["id"].(string)
	v.exec("UPDATE uploads SET expiresAt='2000' WHERE status='paused'")
	v.cleanup()
	if _, e := os.Stat(v.path(u)); !os.IsNotExist(e) {
		t.Fatal("未过期")
	}
	v.exec("UPDATE settings SET reserveBytes=?", int64(1)<<50)
	initial["sha256"] = random(32)
	a.req("POST", "uploads", initial, 507)
	b, h := form(fixture(), nil)
	pr := obj(a.req("POST", "save-previews", b, 200, "Content-Type", h))
	p := a.post("profiles", M{"name": "小文件"})["id"]
	a.req("POST", "save-previews/"+pr["id"].(string)+"/commit", M{"profileId": p, "titleId": tid}, 200, "Idempotency-Key", id())
	v.verifyAll()
	if fileSHA(filepath.Join(v.dir, "games", g["id"].(string))) != digest(raw) {
		t.Fatal("文件不匹配")
	}
}
