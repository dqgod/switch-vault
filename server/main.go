package main

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"database/sql"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"encoding/pem"
	"errors"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"log"
	"math/big"
	_ "modernc.org/sqlite"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"regexp"
	"runtime"
	"strings"
	sv "switchvault"
	"sync"
	"syscall"
	"time"
	"unicode/utf8"
)

const version = "0.2.1-dev"

//go:embed schema.sql
var schema string

type M = map[string]any
type vault struct {
	db      *sql.DB
	dir, fp string
	mu      sync.Mutex
	pairingState
	logins  map[string][]time.Time
	uploads sync.Map
	hasher  chan struct{}
}

var validID = regexp.MustCompile("^[a-f0-9]{32}$")
var validHash = regexp.MustCompile("^[a-f0-9]{64}$")
var validTitle = regexp.MustCompile("^[0-9A-F]{16}$")
var validKey = regexp.MustCompile("^[0-9a-zA-Z_-]{16,100}$")

func now() string              { return stamp(time.Now()) }
func stamp(t time.Time) string { return t.UTC().Format("2006-01-02T15:04:05.000Z") }
func random(n int) string {
	b := make([]byte, n)
	_, e := rand.Read(b)
	must(e)
	return hex.EncodeToString(b)
}
func id() string             { return random(16) }
func digest(b []byte) string { return fmt.Sprintf("%x", sha256.Sum256(b)) }
func fileSHA(p string) string {
	f, e := os.Open(p)
	must(e)
	defer f.Close()
	h := sha256.New()
	_, e = io.Copy(h, f)
	must(e)
	return hex.EncodeToString(h.Sum(nil))
}
func must(e error) {
	if e != nil {
		panic(e)
	}
}

type problem struct {
	status        int
	code, message string
}

func fail(status int, code, msg string) { panic(problem{status, code, msg}) }
func check(ok bool, msg string) {
	if !ok {
		fail(400, "invalid", msg)
	}
}
func conflict(ok bool, msg string) {
	if !ok {
		fail(409, "conflict", msg)
	}
}
func permit(ok bool) {
	if !ok {
		fail(403, "forbidden", "没有权限，请检查设备和玩家授权")
	}
}
func need(ok bool) {
	if !ok {
		fail(404, "missing", "没有找到记录或文件")
	}
}
func clean(s string, n int) string {
	s = strings.TrimSpace(s)
	check(s != "" && utf8.RuneCountInString(s) <= n && !strings.ContainsAny(s, "\x00\r\n"), "名称为空、超长或含非法字符")
	return s
}
func decode(r *http.Request, v any) {
	d := json.NewDecoder(io.LimitReader(r.Body, 64<<10))
	d.DisallowUnknownFields()
	check(d.Decode(v) == nil && d.Decode(new(any)) == io.EOF, "请求格式有误")
}
func (v *vault) path(parts ...string) string {
	return filepath.Join(append([]string{v.dir}, parts...)...)
}
func (v *vault) exec(s string, args ...any) int64 {
	r, e := v.db.Exec(s, args...)
	must(e)
	n, e := r.RowsAffected()
	must(e)
	return n
}
func (v *vault) rows(s string, args ...any) []M {
	rows, e := v.db.Query(s, args...)
	must(e)
	defer rows.Close()
	cols, e := rows.Columns()
	must(e)
	result := []M{}
	for rows.Next() {
		a := make([]any, len(cols))
		p := make([]any, len(a))
		for i := range a {
			p[i] = &a[i]
		}
		must(rows.Scan(p...))
		m := M{}
		for i, k := range cols {
			m[k] = a[i]
			// SQLite 的 BOOLEAN 列也可能按 INTEGER 返回。只在这里转换。
			switch k {
			case "revoked", "available", "external", "favorite", "deleted", "protected", "published", "verified", "purged":
				if n, ok := a[i].(int64); ok {
					m[k] = n != 0
				}
			}
		}
		result = append(result, m)
	}
	must(rows.Err())
	return result
}
func (v *vault) one(s string, args ...any) M {
	a := v.rows(s, args...)
	if len(a) == 0 {
		return nil
	}
	return a[0]
}
func (v *vault) num(s string, args ...any) int64 {
	var n int64
	must(v.db.QueryRow(s, args...).Scan(&n))
	return n
}
func syncDir(dir string) {
	if runtime.GOOS != "windows" {
		d, e := os.Open(dir)
		must(e)
		defer d.Close()
		must(d.Sync())
	}
}
func (v *vault) initCert(ip string) {
	crt, key := v.path("server.crt"), v.path("server.key")
	if _, e := os.Stat(crt); errors.Is(e, os.ErrNotExist) {
		if _, e = os.Stat(key); !errors.Is(e, os.ErrNotExist) {
			panic("证书缺失，保留私钥，请从备份恢复证书")
		}
		priv, e := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		must(e)
		serial, e := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 126))
		must(e)
		tpl := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: "Switch Vault"}, NotBefore: time.Now().Add(-24 * time.Hour), NotAfter: time.Now().AddDate(2, 0, 0), KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth}, DNSNames: []string{"localhost"}, IPAddresses: []net.IP{net.ParseIP("127.0.0.1")}}
		if addr := net.ParseIP(ip); addr != nil {
			tpl.IPAddresses = append(tpl.IPAddresses, addr)
		}
		der, e := x509.CreateCertificate(rand.Reader, tpl, tpl, &priv.PublicKey, priv)
		must(e)
		b, e := x509.MarshalPKCS8PrivateKey(priv)
		must(e)
		must(os.WriteFile(key, pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: b}), 0600))
		must(os.WriteFile(crt, pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}), 0600))
	}
	pair, e := tls.LoadX509KeyPair(crt, key)
	must(e)
	v.fp = digest(pair.Certificate[0])
}
func openVault(dir, ip, password string) *vault {
	abs, e := filepath.Abs(dir)
	must(e)
	v := &vault{dir: abs, logins: map[string][]time.Time{}, hasher: make(chan struct{}, 2)}
	for _, sub := range []string{"saves", "games", "uploads", "preview", "tmp", "covers"} {
		must(os.MkdirAll(v.path(sub), 0700))
	}
	v.db, e = sql.Open("sqlite", v.path("vault.db"))
	must(e)
	v.db.SetMaxOpenConns(1)
	v.exec("PRAGMA foreign_keys=ON;PRAGMA busy_timeout=5000;PRAGMA journal_mode=WAL;PRAGMA synchronous=FULL")
	revision := v.num("PRAGMA user_version")
	if revision > 2 {
		panic("数据库版本过新，禁止降级")
	}
	if revision < 2 {
		tx, e := v.db.Begin()
		must(e)
		defer tx.Rollback()
		if revision < 1 {
			_, e = tx.Exec(schema)
			must(e)
		}
		// 原有任务从 0 开始，仍接受没有序号的旧客户端。
		_, e = tx.Exec("ALTER TABLE tasks ADD COLUMN sequence INTEGER NOT NULL DEFAULT 0; PRAGMA user_version=2")
		must(e)
		must(tx.Commit())
	}
	if v.num("SELECT COUNT(*) FROM settings") == 0 {
		if !validAdminPassword(password) {
			panic(fmt.Sprintf("首次启动请通过密码文件设置管理员密码，至少 %d 个字符，最多 512 字节", minPasswordChars))
		}
		salt := id()
		v.exec("INSERT INTO settings(id,salt,hash) VALUES (1,?,?)", salt, passwordHash(password, salt))
	}
	v.initCert(ip)
	return v
}
func main() {
	dir := flag.String("data", "data", "独立数据目录")
	addr := flag.String("listen", "127.0.0.1:8443", "监听地址")
	ip := flag.String("ip", "127.0.0.1", "证书 IP")
	pw := flag.String("password-file", "", "首次初始化密码文件")
	verify := flag.Bool("verify", false, "校验完整备份")
	inspect := flag.String("inspect", "", "只读核验 NSP 或 NSZ 清单与内容摘要")
	flag.Parse()
	if *inspect != "" {
		info := inspectPackage(*inspect, strings.ToLower(filepath.Ext(*inspect)))
		must(json.NewEncoder(os.Stdout).Encode(info))
		if !info.Verified {
			os.Exit(2)
		}
		return
	}
	password := ""
	if *pw != "" {
		b, e := os.ReadFile(*pw)
		must(e)
		password = strings.TrimRight(string(b), "\r\n")
	}
	v := openVault(*dir, *ip, password)
	defer v.db.Close()
	if *verify {
		v.verifyAll()
		fmt.Println("数据库及文件校验通过")
		return
	}
	v.reconcile()
	srv := &http.Server{Addr: *addr, Handler: v.handler(), ReadHeaderTimeout: 10 * time.Second, ReadTimeout: 30 * time.Minute, IdleTimeout: 90 * time.Second, MaxHeaderBytes: 32 << 10, TLSConfig: &tls.Config{MinVersion: tls.VersionTLS12}}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	drained := make(chan struct{})
	go func() {
		defer close(drained)
		<-ctx.Done()
		c, cancel := context.WithTimeout(context.Background(), 25*time.Second)
		defer cancel()
		if e := srv.Shutdown(c); e != nil {
			log.Print("停机等待超时，保留所有已确认的断点")
		}
	}()
	go func() {
		t := time.NewTicker(time.Hour)
		defer t.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-t.C:
				v.cleanup()
			}
		}
	}()
	_, port, _ := net.SplitHostPort(*addr)
	log.Printf("Switch Vault %s https://%s:%s SHA256 %s", version, *ip, port, v.fp)
	if e := srv.ListenAndServeTLS(v.path("server.crt"), v.path("server.key")); !errors.Is(e, http.ErrServerClosed) {
		log.Fatal(e)
	}
	<-drained
}
func (v *vault) handler() http.Handler {
	web, e := fs.Sub(sv.Assets, "web")
	must(e)
	static := http.FileServer(http.FS(web))
	mux := http.NewServeMux()
	mux.Handle("GET /", static)
	v.authRoutes(mux)
	v.ssoRoutes(mux)
	v.saveRoutes(mux)
	v.gameRoutes(mux)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h := w.Header()
		h.Set("Cache-Control", "no-store")
		h.Set("X-Content-Type-Options", "nosniff")
		h.Set("Referrer-Policy", "same-origin")
		h.Set("Content-Security-Policy", "default-src 'self'; script-src 'self'; worker-src 'self'; style-src 'self'; img-src 'self'; base-uri 'none'; frame-ancestors 'none'; object-src 'none'; form-action 'self'")
		mux.ServeHTTP(w, r)
	})
}

type call struct {
	*vault
	w                        http.ResponseWriter
	r                        *http.Request
	actor, requestID, object string
}

// ServeContent 可能直接写出 206、304 或 416，记录实际返回码。
type auditWriter struct {
	http.ResponseWriter
	status int
}

func (a *auditWriter) WriteHeader(code int) {
	if a.status != 0 {
		return
	}
	a.status = code
	a.ResponseWriter.WriteHeader(code)
}
func (a *auditWriter) Write(b []byte) (int, error) {
	if a.status == 0 {
		a.WriteHeader(http.StatusOK)
	}
	return a.ResponseWriter.Write(b)
}
func (a *auditWriter) Unwrap() http.ResponseWriter { return a.ResponseWriter }

func (c *call) admin() bool { return c.actor == "admin" }
func (c *call) obj() string {
	x := c.r.PathValue("id")
	check(validID.MatchString(x), "记录编号无效")
	return x
}
func (v *vault) route(mux *http.ServeMux, method, path, role string, fn func(*call) any) {
	mux.HandleFunc(method+" /api/v1/"+path, func(w http.ResponseWriter, r *http.Request) {
		observed := &auditWriter{ResponseWriter: w}
		w = observed
		c := &call{vault: v, r: r, w: w, requestID: id(), actor: "guest"}
		status := 200
		w.Header().Set("X-Request-ID", c.requestID)
		defer func() {
			if e := recover(); e != nil {
				p, ok := e.(problem)
				if !ok {
					log.Printf("%s internal error %T", c.requestID, e)
					p = problem{500, "internal", "操作失败，请检查存储和服务日志"}
				}
				status = p.status
				w.Header().Set("Content-Type", "application/json")
				w.WriteHeader(status)
				json.NewEncoder(w).Encode(M{"code": p.code, "message": p.message, "requestId": c.requestID, "retryable": status >= 500 || status == 429})
			}
			if observed.status != 0 {
				status = observed.status
			}
			if method != "GET" || status >= 400 || strings.Contains(path, "/archive") || strings.Contains(path, "/content") ||
				strings.HasSuffix(path, "/install-index") || strings.Contains(path, "/nca/") {
				action := method + " " + path
				if x := r.PathValue("id"); validKey.MatchString(x) {
					action = strings.Replace(action, "{id}", x, 1)
				}
				if x := r.PathValue("contentId"); validID.MatchString(x) {
					action = strings.Replace(action, "{contentId}", x, 1)
				}
				if c.object != "" {
					action += " " + c.object
				}
				if _, err := v.db.Exec("INSERT INTO audit VALUES(?,?,?,?,?)", now(), c.actor, action, status, c.requestID); err != nil {
					log.Println("审计落盘失败", c.requestID)
				}
			}
		}()
		if method != "GET" && method != "HEAD" && (role == "public" || r.Header.Get("Authorization") == "") && role != "pair" {
			permit(r.Header.Get("Origin") == "https://"+r.Host)
		}
		if role != "public" && role != "pair" {
			c.authenticate()
			if role == "admin" {
				permit(c.admin())
			}
			if role == "device" {
				permit(!c.admin())
			}
		}
		result := fn(c)
		if result != nil {
			w.Header().Set("Content-Type", "application/json; charset=utf-8")
			json.NewEncoder(w).Encode(result)
		}
	})
}
