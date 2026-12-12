package main

import (
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

const taskSelect = "SELECT *, 'upload' AS kind,'' AS deviceId FROM uploads "

func (v *vault) task(id string) M { x := v.one(taskSelect+"WHERE id=?", id); need(x != nil); return x }

func requireLiveUpload(t M) {
	if t["status"] != "done" && t["status"] != "checking" && t["expiresAt"].(string) <= now() {
		fail(410, "expired", "上传任务已过期，请从游戏库重新上传")
	}
}

// 原任务成功后，正式文件也可能缺失或已经隔离。不能把复用结果当成修复成功。
func (v *vault) availableGame(g M) M {
	if g != nil && g["available"] == true {
		stat, err := os.Stat(v.path("games", g["id"].(string)))
		if err == nil && stat.Mode().IsRegular() && stat.Size() == g["size"] {
			return g
		}
	}
	fail(409, "game_unavailable", "同一游戏文件已入库，但服务器原件不可用。请核查存储或从备份还原。")
	return nil
}

func (v *vault) uploadLock(key string) func() {
	x, _ := v.uploads.LoadOrStore(key, &sync.Mutex{})
	mu := x.(*sync.Mutex)
	mu.Lock()
	return mu.Unlock
}
func (v *vault) budget(size int64) {
	_, free := capacity(v.dir)
	available := free - v.reserved() - v.num("SELECT reserveBytes FROM settings")
	if size > available {
		fail(507, "capacity", fmt.Sprintf("已扣除存档预留和其他任务，还缺 %.1f MiB", float64(size-available)/(1<<20)))
	}
}
func (c *call) newUpload() any {
	var b struct {
		Name, SHA256 string
		Size         int64
	}
	decode(c.r, &b)
	name := clean(b.Name, 255)
	ext := strings.ToLower(filepath.Ext(name))
	check((ext == ".nsp" || ext == ".nsz" || ext == ".bin") && !strings.ContainsAny(name, "/\\") && validHash.MatchString(b.SHA256) && b.Size > 0 && b.Size <= 1<<40, "请选择有效的 NSP、NSZ 或测试 BIN，最大 1 TiB")
	// 不等整点清理。先拿单任务锁复核到期时间，避免与完整性校验反向加锁。
	for _, old := range c.rows("SELECT id FROM uploads WHERE sha256=? AND size=? AND status IN ('active','paused','failed') AND expiresAt<=?", b.SHA256, b.Size, now()) {
		c.cancel(old["id"].(string), true)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	existing := c.one(taskSelect+"WHERE sha256=? AND size=? AND (status IN ('done','checking') OR (status IN ('active','paused') AND expiresAt>?)) ORDER BY rowid DESC", b.SHA256, b.Size, now())
	if existing != nil {
		if existing["status"] == "done" {
			c.availableGame(c.one("SELECT * FROM games WHERE id=?", existing["gameId"]))
		}
		c.object = existing["id"].(string)
		return existing
	}
	c.budget(b.Size)
	i := id()
	f, e := os.OpenFile(c.path("uploads", i), os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	must(e)
	must(f.Sync())
	must(f.Close())
	syncDir(c.path("uploads"))
	c.exec("INSERT INTO uploads(id,name,size,sha256,expiresAt,updatedAt) VALUES(?,?,?,?,?,?)", i, name, b.Size, b.SHA256, stamp(time.Now().Add(7*24*time.Hour)), now())
	c.object = i
	return c.task(i)
}
func (c *call) appendBlock() any {
	i := c.obj()
	defer c.uploadLock(i)()
	t := c.task(i)
	n := t["offset"].(int64)
	length := c.r.ContentLength
	c.w.Header().Set("Upload-Offset", fmt.Sprint(n))
	conflict(t["status"] == "active" || t["status"] == "paused", "此任务已结束或无法追加")
	requireLiveUpload(t)
	offset, e := strconv.ParseInt(c.r.Header.Get("Upload-Offset"), 10, 64)
	conflict(e == nil && offset == n, "偏移量不一致，请重新获取进度")
	check(length > 0 && length <= 16<<20 && length <= t["size"].(int64)-n, "分块长度不正确（最大 16 MiB）")
	_, free := capacity(c.dir)
	if free < length+c.num("SELECT reserveBytes FROM settings") {
		fail(507, "capacity", "空间不足，已保留进度和存档预留空间")
	}
	f, e := os.OpenFile(c.path("uploads", i), os.O_WRONLY, 0600)
	must(e)
	defer f.Close()
	s, e := f.Stat()
	must(e)
	conflict(s.Size() >= n, "临时文件缺失部分内容，请重新提交")
	if s.Size() > n {
		must(f.Truncate(n))
	}
	_, e = f.Seek(n, 0)
	must(e)
	start := time.Now()
	if _, e = io.CopyN(f, c.r.Body, length); e != nil {
		must(f.Truncate(n))
		fail(400, "interrupted", "分块未收齐，请从已确认位置重试")
	}
	must(f.Sync())
	speed := int64(float64(length) / time.Since(start).Seconds())
	n += length
	c.exec("UPDATE uploads SET status='active',offset=?,updatedAt=?,expiresAt=?,speed=? WHERE id=?", n, now(), stamp(time.Now().Add(7*24*time.Hour)), speed, i)
	c.w.Header().Set("Upload-Offset", fmt.Sprint(n))
	return c.task(i)
}
func (c *call) finishUpload() any {
	i := c.obj()
	defer c.uploadLock(i)()
	t := c.task(i)
	if t["status"] == "done" {
		return c.availableGame(c.one("SELECT * FROM games WHERE id=?", t["gameId"]))
	}
	requireLiveUpload(t)
	conflict(t["offset"] == t["size"] && (t["status"] == "active" || t["status"] == "paused" || t["status"] == "checking"), "任务尚未完成或需要重新提交")
	c.exec("UPDATE uploads SET status='checking',speed=0 WHERE id=?", i)
	c.hasher <- struct{}{}
	defer func() {
		<-c.hasher
		// 未知存储故障时可重新提交校验，禁止把任务永久留在校验中。
		if p := recover(); p != nil {
			c.db.Exec("UPDATE uploads SET status='paused',message='校验中断，请重新提交' WHERE id=? AND status='checking'", i)
			panic(p)
		}
	}()
	p := c.path("uploads", i)
	s, e := os.Stat(p)
	if e != nil || s.Size() != t["size"] || fileSHA(p) != t["sha256"] {
		c.exec("UPDATE uploads SET status='failed',message='文件大小或 SHA-256 不一致',updatedAt=? WHERE id=?", now(), i)
		fail(422, "digest", "文件大小或 SHA-256 不一致，请重新选择原文件")
	}
	name := t["name"].(string)
	ext := filepath.Ext(name)
	info := inspectPackage(p, strings.ToLower(ext))
	c.mu.Lock()
	defer c.mu.Unlock()
	g := c.one("SELECT * FROM games WHERE sha256=?", t["sha256"])
	if g != nil {
		c.availableGame(g)
	} else {
		// 同一卷上硬链接，事务前崩溃仍有原始上传。文件名由任务 ID 决定。
		dest := c.path("games", i)
		if err := os.Link(p, dest); err != nil {
			d, e := os.Stat(dest)
			if e != nil || !os.SameFile(s, d) {
				must(err)
			}
		}
		syncDir(c.path("games"))
		c.exec("INSERT INTO games(id,title,titleId,version,contentVersion,size,sha256,format,verified,reason,createdAt) VALUES (?,?,?,?,?,?,?,?,?,?,?)", i, strings.TrimSuffix(name, ext), info.ID, info.Version, info.ContentVersion, t["size"], t["sha256"], strings.ToUpper(ext[1:]), info.Verified, info.Reason, now())
		g = c.one("SELECT * FROM games WHERE id=?", i)
	}
	c.exec("UPDATE uploads SET status='done',message='',updatedAt=?,gameId=? WHERE id=?", now(), g["id"], i)
	os.Remove(p)
	return g
}
func (v *vault) cancel(i string, expired bool) {
	defer v.uploadLock(i)()
	t := v.task(i)
	if expired && (t["expiresAt"].(string) > now() || t["status"] == "done" || t["status"] == "checking") {
		return
	}
	conflict(t["status"] != "done" && t["status"] != "checking", "无法取消已完成或校验中的上传")
	v.exec("UPDATE uploads SET status='canceled',speed=0,updatedAt=? WHERE id=?", now(), i)
	if e := os.Remove(v.path("uploads", i)); e != nil && !os.IsNotExist(e) {
		must(e)
	}
}
func (v *vault) uploadRoutes(m *http.ServeMux) {
	v.route(m, "GET", "uploads/{id}", "admin", func(c *call) any { return v.task(c.obj()) })
	v.route(m, "POST", "uploads", "admin", func(c *call) any { return c.newUpload() })
	v.route(m, "HEAD", "uploads/{id}", "admin", func(c *call) any {
		t := c.task(c.obj())
		conflict(t["status"] != "canceled", "任务已取消或过期")
		requireLiveUpload(t)
		c.w.Header().Set("Upload-Offset", fmt.Sprint(t["offset"]))
		c.w.Header().Set("Upload-Length", fmt.Sprint(t["size"]))
		return nil
	})
	v.route(m, "PATCH", "uploads/{id}", "admin", func(c *call) any { return c.appendBlock() })
	v.route(m, "POST", "uploads/{id}/complete", "admin", func(c *call) any { return c.finishUpload() })
	v.route(m, "DELETE", "uploads/{id}", "admin", func(c *call) any { v.cancel(c.obj(), false); return M{"ok": true} })
	v.route(m, "POST", "uploads/{id}/retry", "admin", func(c *call) any {
		i := c.obj()
		defer c.uploadLock(i)()
		t := c.task(i)
		conflict(t["status"] == "failed", "仅失败任务可以重置")
		requireLiveUpload(t)
		conflict(v.one("SELECT id FROM games WHERE id=?", i) == nil, "已有完整游戏，请检查记录")
		if _, err := os.Stat(v.path("games", i)); !os.IsNotExist(err) {
			fail(409, "orphan", "存在待核实的正式文件，无法重置原任务")
		}
		f, e := os.OpenFile(v.path("uploads", i), os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0600)
		must(e)
		must(f.Close())
		v.exec("UPDATE uploads SET status='paused',offset=0,message='',updatedAt=?,expiresAt=? WHERE id=?", now(), stamp(time.Now().Add(7*24*time.Hour)), i)
		return v.task(i)
	})
}
