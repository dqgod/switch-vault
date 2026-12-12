package main

import (
	"bytes"
	"image"
	_ "image/jpeg"
	_ "image/png"
	"io"
	"net/http"
	"os"
	"regexp"
	"strconv"
	"strings"
	"time"
)

var kinds = regexp.MustCompile("^(download|install|restore|backup)$")
var states = regexp.MustCompile("^(active|paused|checking|done|failed|pending|canceled)$")

func (v *vault) gameRoutes(m *http.ServeMux) {
	v.uploadRoutes(m)
	v.distributionRoutes(m)
	v.route(m, "GET", "games", "both", func(c *call) any {
		return v.rows("SELECT * FROM games WHERE ? OR (published=1 AND verified=1 AND available=1) ORDER BY rowid DESC", c.admin())
	})
	v.route(m, "PATCH", "games/{id}", "admin", func(c *call) any {
		var b struct {
			Title, TitleID, Version *string
			Published               *bool
		}
		decode(c.r, &b)
		i := c.obj()
		v.mu.Lock()
		defer v.mu.Unlock()
		g := v.one("SELECT * FROM games WHERE id=?", i)
		need(g != nil)
		if b.Title != nil {
			g["title"] = clean(*b.Title, 180)
		}
		if b.TitleID != nil {
			x := strings.ToUpper(*b.TitleID)
			check(x == "" || validTitle.MatchString(x), "Title ID 无效")
			conflict(g["verified"] != true || x == g["titleId"], "Title ID 与包内清单冲突")
			g["titleId"] = x
		}
		if b.Version != nil {
			check(len(*b.Version) <= 80, "版本号过长")
			g["version"] = *b.Version
		}
		if b.Published != nil {
			g["published"] = *b.Published
		}
		if g["published"] == true {
			conflict(g["verified"] == true && g["available"] == true, "无法上架，请检查本体清单和文件完整性")
			conflict(v.one("SELECT 1 FROM games WHERE titleId=? AND contentVersion=? AND verified=1 AND id<>? AND (published=1 OR rowid < (SELECT rowid FROM games WHERE id=?))", g["titleId"], g["contentVersion"], i, i) == nil, "相同游戏版本已有不同摘要的文件，请核查")
		}
		v.exec("UPDATE games SET title=?,titleId=?,version=?,published=? WHERE id=?", g["title"], g["titleId"], g["version"], g["published"], i)
		return g
	})
	v.route(m, "GET", "games/{id}/content", "both", func(c *call) any {
		i := c.obj()
		g := v.one("SELECT * FROM games WHERE id=? AND available=1", i)
		need(g != nil)
		permit(c.admin() || (g["published"] == true && g["verified"] == true))
		c.serveFile(v.path("games", i), g["sha256"].(string), i+"."+strings.ToLower(g["format"].(string)))
		return nil
	})
	v.route(m, "PUT", "games/{id}/cover", "admin", func(c *call) any {
		i := c.obj()
		need(v.one("SELECT 1 FROM games WHERE id=?", i) != nil)
		b, e := io.ReadAll(io.LimitReader(c.r.Body, (4<<20)+1))
		check(e == nil && len(b) <= 4<<20, "封面不能大于 4 MiB")
		cfg, t, e := image.DecodeConfig(bytes.NewReader(b))
		check(e == nil && (t == "jpeg" || t == "png") && cfg.Width <= 4096 && cfg.Height <= 4096, "请选择不超过 4096 × 4096 的 PNG 或 JPEG")
		_, _, e = image.Decode(bytes.NewReader(b))
		check(e == nil, "封面内容有误")
		p := v.path("tmp", id())
		defer os.Remove(p)
		must(os.WriteFile(p, b, 0600))
		must(os.Rename(p, v.path("covers", i)))
		v.exec("UPDATE games SET cover=? WHERE id=?", "/api/v1/games/"+i+"/cover", i)
		return v.one("SELECT * FROM games WHERE id=?", i)
	})
	v.route(m, "GET", "games/{id}/cover", "both", func(c *call) any {
		need(v.one("SELECT 1 FROM games WHERE id=? AND (? OR (published=1 AND available=1))", c.obj(), c.admin()) != nil)
		http.ServeFile(c.w, c.r, v.path("covers", c.obj()))
		return nil
	})
	v.route(m, "GET", "tasks", "both", func(c *call) any {
		a := []M{}
		if c.admin() {
			a = v.rows(taskSelect + "ORDER BY rowid DESC")
			for _, t := range a {
				if t["status"] == "active" && t["updatedAt"].(string) < stamp(time.Now().Add(-30*time.Second)) {
					t["status"] = "paused"
					t["speed"] = 0
				}
			}
		}
		devices := v.rows("SELECT * FROM tasks WHERE ? OR deviceId=? ORDER BY updatedAt DESC", c.admin(), c.actor)
		cutoff := stamp(time.Now().Add(-30 * time.Second))
		for _, t := range devices {
			if t["kind"] == "download" && (t["status"] == "active" || t["status"] == "checking") {
				t["stale"] = t["updatedAt"].(string) < cutoff
			}
		}
		return append(a, devices...)
	})
	v.route(m, "PUT", "device-tasks/{id}", "device", func(c *call) any {
		var t struct {
			Kind, Name, Status, Message, GameID string
			Size, Offset, Speed                 int64
		}
		decode(c.r, &t)
		i := c.r.PathValue("id")
		check(validKey.MatchString(i) && kinds.MatchString(t.Kind) && states.MatchString(t.Status) && t.Offset >= 0 && t.Size >= t.Offset && t.Speed >= 0 && len(t.Name) <= 512 && len(t.Message) <= 1000, "任务内容无效")
		// 序号放在查询参数中，旧版 v1 服务器仍能接收同一 JSON。
		var seq int64
		if raw, present := c.r.URL.Query()["seq"]; present {
			check(len(raw) == 1, "任务序号重复")
			n, err := strconv.ParseInt(raw[0], 10, 64)
			check(err == nil && n > 0, "任务序号应为正整数")
			seq = n
		}
		v.mu.Lock()
		defer v.mu.Unlock()
		// 下载允许失败后重试。安装或导入的迟到检查不能抹掉待核实和失败结果。
		applied := v.exec(`INSERT INTO tasks(id,deviceId,kind,name,size,offset,status,message,gameId,speed,updatedAt,sequence)
 VALUES(?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(deviceId,id) DO UPDATE SET
 offset=excluded.offset,status=excluded.status,message=excluded.message,speed=excluded.speed,
 updatedAt=excluded.updatedAt,sequence=excluded.sequence
 WHERE tasks.status NOT IN ('done','canceled') AND tasks.kind=excluded.kind
 AND tasks.size=excluded.size AND tasks.gameId=excluded.gameId
 AND (tasks.sequence=0 OR excluded.sequence>tasks.sequence)
 AND (tasks.kind='download' OR tasks.status NOT IN ('pending','failed') OR excluded.status IN ('failed','done','canceled'))`,
			i, c.actor, t.Kind, t.Name, t.Size, t.Offset, t.Status, t.Message, t.GameID, t.Speed, now(), seq)
		actual := v.one("SELECT * FROM tasks WHERE id=? AND deviceId=?", i, c.actor)
		c.object = t.Kind + " " + t.Status
		if applied == 0 {
			c.object += " ignored, current " + actual["status"].(string)
		}
		actual["applied"] = applied != 0
		return actual
	})
}
