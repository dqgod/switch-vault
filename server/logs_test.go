package main

import (
	"encoding/json"
	"net/url"
	"strings"
	"testing"
	"time"
)

func TestLogSearchPagination(t *testing.T) {
	v, admin := env(t)
	device, _ := admin.pair()
	task := id()
	key := "device-tasks/" + task
	for _, status := range []string{"checking", "pending", "failed"} {
		device.req("PUT", key, M{"kind": "restore", "name": "测试", "status": status}, 200)
	}
	// 在目标任务之后生成超过一页旧版日志限制的独立操作。
	v.exec(`WITH RECURSIVE series(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM series WHERE n<350)
		INSERT INTO audit SELECT ?, 'admin', 'PATCH uploads/' || ?, 200, 'chunk-' || n FROM series`, now(), id())
	if len(admin.list("logs")) != 300 {
		t.Fatal("旧版无参数日志接口不兼容")
	}
	type page struct {
		Items []M
		Next  string
	}
	query := func(term, before string) page {
		p := "logs?limit=2&q=" + url.QueryEscape(term)
		if before != "" {
			p += "&before=" + before
		}
		var result page
		must(json.Unmarshal(admin.req("GET", p, nil, 200).Body.Bytes(), &result))
		return result
	}
	first := query(strings.ToUpper(task), "")
	if len(first.Items) != 2 || first.Next == "" || !strings.Contains(first.Items[0]["action"].(string), "failed") {
		t.Fatalf("未先过滤再分页 %v", first)
	}
	// 翻页期间插入一条匹配记录，下一页不应重复或漏掉既有操作。
	v.exec("INSERT INTO audit VALUES (?,?,?,?,?)", now(), "admin", "GET "+task, 200, id())
	next := query(task, first.Next)
	if len(next.Items) != 1 || next.Next != "" || !strings.Contains(next.Items[0]["action"].(string), "checking") {
		t.Fatalf("翻页不稳定 %v", next)
	}
	if _, found := next.Items[0]["cursor"]; found {
		t.Fatal("查询游标混入日志内容")
	}
	if len(query("%_", "").Items) != 0 || len(query("PATCH uploads", "").Items) != 2 ||
		len(query(next.Items[0]["requestId"].(string), "").Items) != 1 || len(query("", "").Items) != 2 {
		t.Fatal("未按字面关键词、请求编号或空条件查询")
	}
	device.req("GET", "logs?q="+task, nil, 403)
	(&agent{v: v}).req("GET", "logs?before=1", nil, 401)
	for _, bad := range []string{"before=0", "before=xx", "limit=101", "limit=0", "q=one&q=two", "q=" + strings.Repeat("x", 129)} {
		admin.req("GET", "logs?"+bad, nil, 400)
	}
}

func TestStaleDeviceDownloadIsDisplayOnly(t *testing.T) {
	v, admin := env(t)
	device, _ := admin.pair()
	path := "device-tasks/" + id()
	job := M{"kind": "download", "name": "测试", "offset": 30, "size": 60, "speed": 10}
	for _, state := range []string{"active", "checking", "paused", "done"} {
		job["status"] = state
		device.req("PUT", path, job, 200)
		if admin.list("tasks")[0]["stale"] == true {
			t.Fatal("刚上报的任务不应标记为陈旧")
		}
		v.exec("UPDATE tasks SET updatedAt=?", stamp(time.Now().Add(-time.Minute)))
		tm := admin.list("tasks")[0]
		if (tm["stale"] == true) != (state == "active" || state == "checking") ||
			tm["status"] != state || tm["offset"] != float64(30) || tm["speed"] != float64(10) ||
			v.num("SELECT count(*) FROM tasks WHERE status=? AND offset=30 AND speed=10", state) != 1 {
			t.Fatalf("陈旧标记不应改变上报记录 %v", tm)
		}
	}
}
