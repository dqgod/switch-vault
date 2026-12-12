package main

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type zipSample struct {
	name, data string
	mode       os.FileMode
}

func makeSampleZIP(t *testing.T, items ...zipSample) string {
	t.Helper()
	p := filepath.Join(t.TempDir(), "sample.zip")
	f, e := os.Create(p)
	if e != nil {
		t.Fatal(e)
	}
	defer f.Close()
	w := zip.NewWriter(f)
	for i, item := range items {
		h := &zip.FileHeader{Name: item.name, Method: uint16(i%2) * zip.Deflate}
		if item.mode != 0 {
			h.SetMode(item.mode)
		}
		part, e := w.CreateHeader(h)
		if e != nil {
			t.Fatal(e)
		}
		if _, e = part.Write([]byte(item.data)); e != nil {
			t.Fatal(e)
		}
	}
	if e = w.Close(); e != nil {
		t.Fatal(e)
	}
	return p
}

func TestZIPFixture(t *testing.T) {
	p := filepath.Join("..", "docs", "fixtures", "save-v1-test.zip")
	m, external, e := inspectZip(p)
	if e != nil || external || m.TitleID != "010000000000F000" || m.GameVersion != nil || len(m.Files) != 2 || m.Files[0].Size != 0 || m.Files[1].Path != "slot/进度.dat" || m.Files[1].Size != 3 || len(m.EmptyDirs) != 1 || m.EmptyDirs[0] != "extra" {
		t.Fatal(m, external, e)
	}
}

func TestZIPExternalRoundtrip(t *testing.T) {
	p := makeSampleZIP(t, zipSample{"empty.bin", "", 0}, zipSample{"slot/进度.dat", "abc", 0}, zipSample{"extra/", "", 0}, zipSample{"slot/", "", 0})
	m, external, e := inspectZip(p)
	if e != nil || !external || m.TitleID != "" {
		t.Fatal(m, e)
	}
	m.TitleID = "0100123400000000"
	m.Note = "来自电脑"
	dst := filepath.Join(t.TempDir(), "new.zip")
	if e = normalizeZip(p, dst, m); e != nil {
		t.Fatal(e)
	}
	if e = normalizeZip(p, dst, m); e == nil {
		t.Fatal("覆盖已有版本")
	}
	after, external, e := inspectZip(dst)
	if e != nil || external || after.TitleID != m.TitleID || after.Note != m.Note || len(after.EmptyDirs) != 1 || after.EmptyDirs[0] != "extra" || after.Files[1].SHA256 != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" {
		t.Fatal(after, e)
	}
	bad := filepath.Join(t.TempDir(), "changed.zip")
	m.Files[0].Size = 10
	if normalizeZip(p, bad, m) == nil {
		t.Fatal("接收与预览不符的存档")
	}
	if _, e = os.Stat(bad); !os.IsNotExist(e) {
		t.Fatal("不应保留失败文件")
	}
}

func TestZIPRejectPaths(t *testing.T) {
	for _, p := range []string{"../x", "/root", "z/../a", "./file", `a\b`, "C:/abc", "foo.", "con.txt", "foo ", "dir//name", "n\x00l", "a\nb", "a/*", "X:<file>", "f" + strings.Repeat("x", 240), strings.Repeat("a/", 24) + "f"} {
		if _, _, e := inspectZip(makeSampleZIP(t, zipSample{p, "value", 0})); e == nil {
			t.Errorf("允许了无效路径 %q", p)
		}
	}
	for _, items := range [][]zipSample{
		{{"file", "/outside", os.ModeSymlink | 0777}},
		{{"secret", "abc", os.ModeNamedPipe | 0600}},
		{{"file", "a", 0}, {"file", "b", 0}},
		{{"file", "a", 0}, {"File", "b", 0}},
		{{"slot/a", "x", 0}, {"SLOT/b", "y", 0}},
		{{"slot/a", "x", 0}, {"slot", "y", 0}},
		{{"slot", "x", 0}, {"slot/a", "y", 0}},
		{{"slot/", "", 0}},
		{{"MANIFEST.JSON", "bad", 0}, {"file", "x", 0}},
		{{"manifest.json", "{", 0}, {"save/file", "abc", 0}},
		{{"manifest.json", strings.Repeat("x", zipMaxManifest+1), 0}, {"save/file", "abc", 0}},
	} {
		if _, _, e := inspectZip(makeSampleZIP(t, items...)); e == nil {
			t.Errorf("接受了无效条目 %s", items[0].name)
		}
	}
}

func TestZIPRejectInvalidManifest(t *testing.T) {
	m, _, e := inspectZip(filepath.Join("..", "docs", "fixtures", "save-v1-test.zip"))
	if e != nil {
		t.Fatal(e)
	}
	data, _ := json.Marshal(m)
	good := string(data)
	for _, bad := range []string{
		strings.Replace(good, "\"formatVersion\":1", "\"formatVersion\":2", 1),
		strings.Replace(good, "\"extra\"", "\"another\"", 1),
		strings.Replace(good, "\"account\"", "\"device\"", 1),
		strings.Replace(good, "\"size\":3", "\"size\":4", 1),
		strings.Replace(good, "\"size\":0", "\"size\":null", 1),
		strings.Replace(good, "ba7816bf", "ba7816be", 1),
		strings.Replace(good, "{", `{"formatVersion":1,`, 1),
		strings.Replace(good, "{", `{"deviceToken":"unexpected",`, 1),
		good + "{}",
	} {
		p := makeSampleZIP(t, zipSample{"manifest.json", bad, 0}, zipSample{"save/extra/", "", 0}, zipSample{"save/empty.bin", "", 0}, zipSample{"save/slot/进度.dat", "abc", 0})
		if _, _, e = inspectZip(p); e == nil {
			t.Errorf("清单未拒绝 %s", bad)
		}
	}
}
func TestZIPCorrupt(t *testing.T) {
	for i := range 7 {
		p := makeSampleZIP(t, zipSample{"progress", "abc", 0})
		raw, e := os.ReadFile(p)
		if e != nil {
			t.Fatal(e)
		}
		record := bytes.LastIndex(raw, []byte("PK\x01\x02"))
		switch i {
		case 0:
			raw[bytes.Index(raw, []byte("abc"))] ^= 1
		case 1:
			binary.LittleEndian.PutUint32(raw[record+24:], zipMaxExtracted+1)
		case 2:
			binary.LittleEndian.PutUint16(raw[len(raw)-12:], zipMaxNodes+3)
		case 3:
			raw[record+8] |= 1
		case 4:
			raw = raw[:len(raw)-2]
		case 5:
			copy(raw[30:38], []byte("../error"))
		case 6:
			binary.LittleEndian.PutUint32(raw[record+20:], zipMaxPacked)
		}
		if e = os.WriteFile(p, raw, 0600); e != nil {
			t.Fatal(e)
		}
		if _, _, e = inspectZip(p); e == nil {
			t.Errorf("未拒绝损坏的 ZIP %d", i)
		}
	}
}
