package main

import (
	"os"
	"testing"
)

func TestExpiredUploadBeforeScheduledCleanup(t *testing.T) {
	v, a := env(t)
	data := []byte("incomplete-test-data")
	input := M{"name": "new.bin", "size": len(data), "sha256": digest(data)}
	other := a.post("uploads", M{"name": "other.bin", "size": len(data), "sha256": digest([]byte("other"))})["id"].(string)
	otherPath := "uploads/" + other
	a.req("PATCH", otherPath, data[:2], 200, "Upload-Offset", "0")
	expired := a.post("uploads", input)["id"].(string)
	oldPath := "uploads/" + expired
	a.req("PATCH", oldPath, data, 200, "Upload-Offset", "0")
	v.exec("UPDATE uploads SET expiresAt='2000' WHERE id=?", expired)
	a.req("HEAD", oldPath, nil, 410)
	a.req("PATCH", oldPath, data, 410, "Upload-Offset", "0")
	a.req("POST", oldPath+"/complete", nil, 410)
	if len(a.list("games")) != 0 {
		t.Fatal("过期任务误入正式库")
	}
	next := a.post("uploads", input)
	if next["id"] == expired || next["offset"] != float64(0) || v.task(expired)["status"] != "canceled" {
		t.Fatal("重新上传复用了已过期的断点")
	}
	if _, err := os.Stat(v.path(oldPath)); !os.IsNotExist(err) {
		t.Fatal("未释放过期临时文件")
	}
	if a.req("HEAD", otherPath, nil, 200).Header().Get("Upload-Offset") != "2" {
		t.Fatal("影响了另一份上传")
	}
	v.exec("UPDATE uploads SET status='failed',expiresAt='2000' WHERE id=?", other)
	a.req("POST", otherPath+"/retry", nil, 410)
	if v.task(other)["offset"] != int64(2) {
		t.Fatal("已到期的失败任务被重置")
	}
}

func TestCompletedUploadReuseAndMissingOriginal(t *testing.T) {
	v, a := env(t)
	data := sampleNSP()
	input := M{"name": "sample.nsp", "size": len(data), "sha256": digest(data)}
	key := a.post("uploads", input)["id"].(string)
	u := "uploads/" + key
	a.req("PATCH", u, data, 200, "Upload-Offset", "0")
	original := a.post(u+"/complete", nil)
	v.exec("UPDATE uploads SET expiresAt='2000'")
	if a.post("uploads", input)["id"] != key || a.post(u+"/complete", nil)["id"] != original["id"] {
		t.Fatal("完成后的幂等处理不受临时文件期限限制")
	}
	a.req("HEAD", u, nil, 200)
	v.exec("UPDATE games SET available=0")
	for _, p := range []string{"uploads", u + "/complete"} {
		if obj(a.req("POST", p, input, 409))["code"] != "game_unavailable" {
			t.Fatal("没有指出已隔离的正式文件")
		}
	}
	if fileSHA(v.path("games", key)) != digest(data) {
		t.Fatal("复用检查更改了正式文件")
	}
	v.exec("UPDATE games SET available=1")
	must(os.Rename(v.path("games", key), v.path("tmp", key)))
	if obj(a.req("POST", "uploads", input, 409))["code"] != "game_unavailable" {
		t.Fatal("文件刚刚缺失时不应返回成功")
	}
	if len(a.list("tasks")) != 1 || len(a.list("games")) != 1 {
		t.Fatal("复用检查不应生成额外任务或条目")
	}
}
