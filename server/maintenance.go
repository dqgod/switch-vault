package main

import (
	"log"
	"os"
	"time"
)

func (v *vault) cleanup() {
	defer func() {
		if recover() != nil {
			log.Println("清理中断，稍后重试")
		}
	}()
	v.exec("DELETE FROM sessions WHERE expires<=?", time.Now().Unix())
	v.exec("DELETE FROM audit WHERE rowid <= (SELECT max(rowid)-50000 FROM audit)")
	for _, x := range v.rows("SELECT id FROM uploads WHERE status IN ('active','paused','failed') AND expiresAt<=?", now()) {
		v.cancel(x["id"].(string), true)
	}
	for _, x := range v.rows("SELECT id FROM saves WHERE purged=0 AND deleted=1 AND deletedAt<=?", time.Now().Add(-30*24*time.Hour).Unix()) {
		i := x["id"].(string)
		if v.exec("UPDATE saves SET purged=1,available=0 WHERE id=? AND deleted=1 AND favorite=0 AND protected=0", i) > 0 {
			os.Remove(v.path("saves", i+".zip"))
		}
	}
	for _, sub := range []string{"preview", "tmp"} {
		entries, _ := os.ReadDir(v.path(sub))
		for _, f := range entries {
			if validID.MatchString(f.Name()) {
				if stat, err := f.Info(); err == nil && time.Since(stat.ModTime()) > 2*time.Hour {
					os.Remove(v.path(sub, f.Name()))
				}
			}
		}
	}
}
func (v *vault) reconcile() {
	for _, t := range v.rows("SELECT * FROM uploads") {
		i := t["id"].(string)
		p := v.path("uploads", i)
		if t["status"] == "canceled" || t["status"] == "done" {
			os.Remove(p)
			continue
		}
		if g := v.one("SELECT id FROM games WHERE id=? AND sha256=?", i, t["sha256"]); g != nil {
			v.exec("UPDATE uploads SET gameId=id,status='done' WHERE id=?", i)
			os.Remove(p)
			continue
		}
		s, e := os.Stat(p)
		offset := t["offset"].(int64)
		if e != nil || s.Size() < offset {
			v.exec("UPDATE uploads SET status='failed',message='临时文件缺失，请重新提交' WHERE id=?", i)
			continue
		}
		if s.Size() > offset {
			must(os.Truncate(p, offset))
		}
	}
	v.exec("UPDATE uploads SET status='paused',speed=0 WHERE status IN ('active','checking')")
	for _, sub := range []string{"games", "saves"} {
		suffix := ""
		where := ""
		if sub == "saves" {
			suffix = ".zip"
			where = " WHERE purged=0"
		}
		for _, x := range v.rows("SELECT id,size FROM " + sub + where) {
			p := v.path(sub, x["id"].(string)+suffix)
			if s, e := os.Stat(p); e != nil || s.Size() != x["size"] {
				v.exec("UPDATE "+sub+" SET available=0 WHERE id=?", x["id"])
			}
		}
		entries, _ := os.ReadDir(v.path(sub))
		for _, f := range entries {
			n := f.Name()
			if len(n) == 32+len(suffix) && validID.MatchString(n[:32]) && v.one("SELECT id FROM "+sub+" WHERE id=?", n[:32]) == nil {
				log.Print("保留未入索引的文件待核查 ", sub, "/", n)
			}
		}
	}
	v.cleanup()
}
func (v *vault) verifyAll() {
	var status string
	must(v.db.QueryRow("PRAGMA integrity_check").Scan(&status))
	if status != "ok" || v.one("PRAGMA foreign_key_check") != nil {
		panic("索引校验失败")
	}
	for _, x := range v.rows("SELECT id,archiveSha256 FROM saves WHERE purged=0") {
		if fileSHA(v.path("saves", x["id"].(string)+".zip")) != x["archiveSha256"] {
			panic("存档校验失败")
		}
	}
	for _, x := range v.rows("SELECT id,sha256 FROM games") {
		if fileSHA(v.path("games", x["id"].(string))) != x["sha256"] {
			panic("游戏包校验失败")
		}
	}
	for _, x := range v.rows("SELECT id,offset FROM uploads WHERE status NOT IN ('canceled','done')") {
		s, e := os.Stat(v.path("uploads", x["id"].(string)))
		must(e)
		if s.Size() < x["offset"].(int64) {
			panic("上传文件短于确认进度")
		}
	}
}
