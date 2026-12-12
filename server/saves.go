package main

import (
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"
	"unicode/utf8"
)

const maxZip = 512 << 20
const saveSelect = "SELECT id,id AS saveId,profileId,titleId,title,saveType,version,gameVersion,note,deviceId,source,external,favorite,deleted,protected,size,archiveSha256,createdAt,available FROM saves "

type saveRequest struct{ ProfileID, TitleID, Title, Note string }

func (c *call) receiveSave() (string, map[string]string) {
	c.r.Body = http.MaxBytesReader(c.w, c.r.Body, maxZip+1<<20)
	mr, e := c.r.MultipartReader()
	check(e == nil, "请选择 ZIP 文件")
	name := c.path("tmp", id())
	ok := false
	defer func() {
		if !ok {
			os.Remove(name)
		}
	}()
	fields := map[string]string{}
	found := false
	for {
		part, e := mr.NextPart()
		if e == io.EOF {
			break
		}
		check(e == nil, "文件过大或上传中断")
		if part.FormName() != "file" {
			b, e := io.ReadAll(io.LimitReader(part, 4097))
			check(e == nil && len(b) <= 4096 && len(fields) < 20 && utf8.Valid(b), "上传字段不正确")
			fields[part.FormName()] = string(b)
			continue
		}
		check(!found, "一次只能上传一个文件")
		found = true
		f, e := os.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
		must(e)
		defer f.Close()
		n, e := io.Copy(f, io.LimitReader(part, maxZip+1))
		check(e == nil && n > 0 && n <= maxZip, "ZIP 超过 512 MiB、为空或传输中断")
		must(f.Sync())
		must(f.Close())
	}
	check(found, "缺少 ZIP 文件")
	ok = true
	return name, fields
}
func readZip(p string) (Manifest, bool) {
	m, external, e := inspectZip(p)
	if e != nil {
		fail(422, "bad_zip", e.Error())
	}
	return m, external
}
func (c *call) preview() any {
	p, _ := c.receiveSave()
	defer os.Remove(p)
	m, ext := readZip(p)
	i := id()
	s, e := os.Stat(p)
	must(e)
	must(os.Rename(p, c.path("preview", i)))
	return M{"id": i, "titleId": m.TitleID, "gameVersion": m.GameVersion, "note": m.Note, "external": ext, "size": s.Size(), "files": m.Files, "emptyDirs": m.EmptyDirs}
}
func (c *call) canWrite(profile, user string) {
	need(c.one("SELECT 1 FROM profiles WHERE id=?", profile) != nil)
	if !c.admin() {
		permit(c.one("SELECT 1 FROM bindings b JOIN devices d ON b.deviceId=d.id WHERE b.profileId=? AND b.userId=? AND d.id=? AND d.revoked=0", profile, user, c.actor) != nil)
	}
}
func (c *call) createSave(web bool) any {
	key := c.r.Header.Get("Idempotency-Key")
	check(validKey.MatchString(key), "缺少有效的操作编号")
	var b saveRequest
	var p, user, source, device, identity string
	protect := false
	if web {
		decode(c.r, &b)
		p = c.path("preview", c.obj())
		identity = c.obj()
		source = "网页上传"
	} else {
		file, fields := c.receiveSave()
		defer os.Remove(file)
		p = file
		// 部分系统游戏名称包含换行，在网页与日志展示时统一为空格。
		title := strings.Join(strings.Fields(fields["title"]), " ")
		b = saveRequest{fields["profileId"], fields["titleId"], title, fields["note"]}
		user = fields["userId"]
		device = c.actor
		protect = fields["protected"] == "true"
		identity = fileSHA(p)
		source = c.one("SELECT name FROM devices WHERE id=?", device)["name"].(string)
	}
	b.TitleID = strings.ToUpper(b.TitleID)
	check(validTitle.MatchString(b.TitleID), "Title ID 应为 16 位十六进制数")
	if b.Title == "" {
		b.Title = b.TitleID
	}
	b.Title = clean(b.Title, 256)
	check(utf8.RuneCountInString(b.Note) <= 512, "备注超过 512 字")
	c.canWrite(b.ProfileID, user)
	op := c.actor + ":" + key
	payload, _ := json.Marshal([]any{b, user, protect, identity})
	ph := digest(payload)
	previous := func() M {
		old := c.one("SELECT payload,id FROM saves WHERE operation=?", op)
		if old == nil {
			return nil
		}
		conflict(old["payload"] == ph, "操作编号已用于不同的存档")
		return c.one(saveSelect+"WHERE id=?", old["id"])
	}
	if x := previous(); x != nil {
		return x
	}
	s, e := os.Stat(p)
	need(e == nil)
	if web {
		check(time.Since(s.ModTime()) < time.Hour, "预览已过期，请重新上传")
	}
	m, ext := readZip(p)
	check(web || !ext, "主机备份必须带 v1 清单")
	if ext {
		source = "外部导入"
		m.TitleID = b.TitleID
		m.SaveType = "account"
		m.Note = b.Note
		m.Format = "switch-vault-save"
		m.FormatVersion = 1
		out := c.path("tmp", id())
		defer os.Remove(out)
		must(normalizeZip(p, out, m))
		p = out
		m, _ = readZip(p)
	}
	check(m.TitleID == b.TitleID && m.SaveType == "account", "清单与目标游戏或存档类型不匹配")
	a := fileSHA(p)
	c.mu.Lock()
	defer c.mu.Unlock()
	c.canWrite(b.ProfileID, user)
	if x := previous(); x != nil {
		return x
	}
	i := id()
	dest := c.path("saves", i+".zip")
	if web && !ext {
		// 预览仍可用于有意再建新版本，不共享可修改的临时文件。
		in, e := os.Open(p)
		must(e)
		defer in.Close()
		tmp := c.path("tmp", id())
		defer os.Remove(tmp)
		out, e := os.OpenFile(tmp, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		must(e)
		defer out.Close()
		_, e = io.Copy(out, in)
		must(e)
		must(out.Sync())
		must(out.Close())
		p = tmp
	}
	f, e := os.OpenFile(p, os.O_RDWR, 0)
	must(e)
	defer f.Close()
	must(f.Sync())
	must(f.Close())
	must(os.Rename(p, dest))
	syncDir(filepath.Dir(dest))
	s, e = os.Stat(dest)
	must(e)
	tx, e := c.db.Begin()
	must(e)
	defer tx.Rollback()
	_, e = tx.Exec(`INSERT INTO saves (id,profileId,titleId,title,saveType,version,gameVersion,note,deviceId,source,external,protected,userId,size,archiveSha256,createdAt,operation,payload)
 SELECT ?,?,?,?,'account',coalesce(max(version),0)+1,?,?,?,?,?,?,?,?,?,?,?,? FROM saves WHERE profileId=? AND titleId=? AND saveType='account'`, i, b.ProfileID, b.TitleID, b.Title, m.GameVersion, b.Note, device, source, ext, protect, user, s.Size(), a, now(), op, ph, b.ProfileID, b.TitleID)
	must(e)
	must(tx.Commit())
	c.object = i
	return c.one(saveSelect+"WHERE id=?", i)
}
func (c *call) serveFile(p, sha, name string) {
	f, e := os.Open(p)
	need(e == nil)
	defer f.Close()
	s, e := f.Stat()
	must(e)
	c.w.Header().Set("ETag", `"`+sha+`"`)
	c.w.Header().Set("Content-Disposition", fmt.Sprintf("attachment; filename=%q", name))
	c.w.Header().Set("Content-Type", "application/octet-stream")
	if strings.HasSuffix(name, ".zip") {
		c.w.Header().Set("Content-Type", "application/zip")
	}
	http.ServeContent(c.w, c.r, name, s.ModTime(), f)
}
func (v *vault) saveRoutes(m *http.ServeMux) {
	v.route(m, "POST", "save-previews", "admin", func(c *call) any { return c.preview() })
	v.route(m, "POST", "save-previews/{id}/commit", "admin", func(c *call) any { return c.createSave(true) })
	v.route(m, "POST", "saves", "device", func(c *call) any { return c.createSave(false) })
	v.route(m, "GET", "saves", "both", func(c *call) any {
		s := saveSelect + "WHERE purged=0"
		params := []any{}
		if !c.admin() {
			s += " AND deleted=0 AND available=1 AND profileId IN (SELECT profileId FROM grants WHERE deviceId=?)"
			params = append(params, c.actor)
		}
		for _, k := range []string{"profileId", "titleId", "saveType"} {
			if x := c.r.URL.Query().Get(k); x != "" {
				s += " AND " + k + "=?"
				params = append(params, x)
			}
		}
		return v.rows(s+" ORDER BY rowid DESC", params...)
	})
	v.route(m, "GET", "saves/{id}/archive", "both", func(c *call) any {
		x := v.one(saveSelect+"WHERE id=? AND purged=0 AND deleted=0 AND available=1", c.obj())
		need(x != nil)
		if !c.admin() {
			permit(v.one("SELECT 1 FROM grants WHERE profileId=? AND deviceId=?", x["profileId"], c.actor) != nil)
		}
		p := v.path("saves", c.obj()+".zip")
		sha := x["archiveSha256"].(string)
		if fileSHA(p) != sha {
			v.exec("UPDATE saves SET available=0 WHERE id=?", c.obj())
			fail(409, "corrupt", "存档损坏，已隔离，请查阅备份")
		}
		c.serveFile(p, sha, fmt.Sprintf("SwitchVault-%s-v%d.zip", x["titleId"], x["version"]))
		return nil
	})
	v.route(m, "PATCH", "saves/{id}", "admin", func(c *call) any {
		var b struct {
			Note     *string
			Favorite *bool
		}
		decode(c.r, &b)
		check(b.Note == nil || utf8.RuneCountInString(*b.Note) <= 512, "备注过长")
		need(v.exec("UPDATE saves SET note=coalesce(?,note),favorite=coalesce(?,favorite) WHERE id=? AND deleted=0 AND purged=0", b.Note, b.Favorite, c.obj()) == 1)
		return v.one(saveSelect+"WHERE id=?", c.obj())
	})
	v.route(m, "DELETE", "saves/{id}", "admin", func(c *call) any {
		conflict(v.exec("UPDATE saves SET deleted=1,deletedAt=? WHERE id=? AND favorite=0 AND protected=0 AND deleted=0", time.Now().Unix(), c.obj()) == 1, "收藏、恢复点和已删除版本不可移除")
		return M{"ok": true}
	})
	v.route(m, "POST", "saves/{id}/recover", "admin", func(c *call) any {
		need(v.exec("UPDATE saves SET deleted=0,deletedAt=NULL WHERE id=? AND purged=0", c.obj()) == 1)
		return M{"ok": true}
	})
	v.route(m, "POST", "saves/{id}/release", "device", func(c *call) any {
		var b struct{ UserID, ReplacementID string }
		decode(c.r, &b)
		v.mu.Lock()
		defer v.mu.Unlock()
		x := v.one("SELECT profileId,titleId,rowid FROM saves WHERE id=? AND userId=? AND deviceId=?", c.obj(), b.UserID, c.actor)
		need(x != nil)
		c.canWrite(x["profileId"].(string), b.UserID)
		conflict(v.one("SELECT 1 FROM saves WHERE id=? AND userId=? AND deviceId=? AND profileId=? AND titleId=? AND rowid>? AND protected=1 AND available=1", b.ReplacementID, b.UserID, c.actor, x["profileId"], x["titleId"], x["rowid"]) != nil, "缺少新的保护副本")
		v.exec("UPDATE saves SET protected=0 WHERE id=?", c.obj())
		return M{"ok": true}
	})
}
