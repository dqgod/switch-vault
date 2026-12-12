package main

import (
	"database/sql"
	"path/filepath"
	"strings"
	"testing"
)

func TestTaskSequenceMigrationAndReplay(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "vault.db")
	db, err := sql.Open("sqlite", path)
	must(err)
	_, err = db.Exec(schema)
	must(err)
	_, err = db.Exec(`INSERT INTO devices(id,name,hash) VALUES('test','old','old');
     INSERT INTO tasks VALUES('test-job','test','download','legacy',10,4,'paused','','',0,'earlier')`)
	must(err)
	must(db.Close())
	v := openVault(dir, "127.0.0.1", testPW)
	if v.num("PRAGMA user_version") != 2 || v.num("SELECT COUNT(*) FROM tasks WHERE id='test-job' AND offset=4 AND sequence=0") != 1 {
		t.Fatal("v1 迁移丢失历史任务")
	}
	a := &agent{v: v}
	a.login()
	d, _ := a.pair()
	path = "device-tasks/" + id()
	task := M{"name": "test", "size": 100, "offset": 40, "status": "failed", "kind": "download"}
	for _, suffix := range []string{"?seq=0", "?seq=-1", "?seq=1&seq=2", "?seq=bad", "?seq=9223372036854775808"} {
		d.req("PUT", path+suffix, task, 400)
	}
	if got := obj(d.req("PUT", path+"?seq=5", task, 200)); got["applied"] != true {
		t.Fatal(got)
	}
	token := d.token
	must(v.db.Close())
	v = openVault(dir, "127.0.0.1", "")
	defer v.db.Close()
	d = &agent{v: v, token: token}
	task["offset"] = 1
	task["status"] = "active"
	for _, suffix := range []string{"?seq=3", "?seq=5", ""} {
		got := obj(d.req("PUT", path+suffix, task, 200))
		if got["applied"] != false || got["offset"] != float64(40) || got["status"] != "failed" {
			t.Fatal(got)
		}
	}
	if got := obj(d.req("PUT", path+"?seq=6", task, 200)); got["applied"] != true || got["status"] != "active" {
		t.Fatal(got)
	}
}

func TestTaskLateCheckingAudit(t *testing.T) {
	_, admin := env(t)
	d, _ := admin.pair()
	for _, kind := range []string{"restore", "install"} {
		for _, status := range []string{"failed", "pending"} {
			key := id()
			path := "device-tasks/" + key
			task := M{"kind": kind, "status": status, "message": "sensitive marker"}
			d.req("PUT", path, task, 200)
			task["status"] = "checking"
			got := obj(d.req("PUT", path, task, 200))
			if got["status"] != status || got["applied"] != false {
				t.Fatal(got)
			}
			action := admin.list("logs")[0]["action"].(string)
			if !strings.Contains(action, key+" "+kind+" checking ignored, current "+status) || strings.Contains(action, "sensitive") {
				t.Fatal("未明确记录实际状态", action)
			}
			task["status"] = "done"
			if obj(d.req("PUT", path, task, 200))["applied"] != true {
				t.Fatal("未接受核实结果")
			}
		}
	}
}
