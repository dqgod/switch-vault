package main

import (
	"strings"
	"testing"
)

func TestTaskAuditAndTerminalStatus(t *testing.T) {
	_, admin := env(t)
	device, _ := admin.pair()
	other, _ := admin.pair()
	const secret = "private-note-excluded-from-audit"
	for _, kind := range []string{"install", "restore", "download"} {
		key := id()
		path := "device-tasks/" + key
		job := M{"name": "合成故障注入", "size": 20, "offset": 10, "status": "failed", "kind": kind, "message": secret}
		device.req("PUT", path, job, 200)
		records := admin.list("logs")
		if !strings.Contains(records[0]["action"].(string), key+" "+kind+" failed") || strings.Contains(records[0]["action"].(string), secret) {
			t.Fatal(records[0])
		}
		if len(other.list("tasks")) != 0 {
			t.Fatal("其他主机看到了本机任务")
		}
		job["offset"] = 20
		job["status"] = "done"
		device.req("PUT", path, job, 200)
		job["offset"] = 10
		job["status"] = "active"
		result := obj(device.req("PUT", path, job, 200))
		if result["status"] != "done" || result["offset"] != float64(20) {
			t.Fatal("旧的上报覆盖终态")
		}
	}
}
