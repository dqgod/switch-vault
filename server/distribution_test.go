package main

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"

	"github.com/klauspost/compress/zstd"
)

// Inert fixture; the only "ticket", "certificate", keys and payload are
// artificial markers. The test never publishes to a real instance.
func syntheticNSZ(t *testing.T) ([]byte, []byte) {
	t.Helper()
	const hdr = 16384
	const gap = 32768
	plain := bytes.Repeat([]byte("only-in-the-zstd-stream"), 370000)
	original := make([]byte, hdr+gap+len(plain))
	copy(original, "test-nca-header")
	key := []byte("test-only-key-01")
	block, err := aes.NewCipher(key)
	must(err)
	var ctr [16]byte
	binary.BigEndian.PutUint64(ctr[8:], (hdr+gap)/16)
	cipher.NewCTR(block, ctr[:]).XORKeyStream(original[hdr+gap:], plain)
	prefix := make([]byte, hdr+16+2*64)
	copy(prefix, original[:hdr])
	copy(prefix[hdr:], "NCZSECTN")
	order := binary.LittleEndian
	order.PutUint64(prefix[hdr+8:], 2)
	section := prefix[hdr+16:]
	order.PutUint64(section, hdr)
	order.PutUint64(section[8:], gap)
	order.PutUint64(section[16:], 1)
	section = section[64:]
	order.PutUint64(section, hdr+gap)
	order.PutUint64(section[8:], uint64(len(plain)))
	order.PutUint64(section[16:], 3)
	copy(section[32:], key)
	enc, err := zstd.NewWriter(nil, zstd.WithEncoderConcurrency(1))
	must(err)
	payload := enc.EncodeAll(append(make([]byte, gap), plain...), prefix)
	enc.Close()
	var directory, names, body bytes.Buffer
	add := func(name string, data []byte) {
		must(binary.Write(&directory, order, []uint64{uint64(body.Len()), uint64(len(data)), uint64(names.Len())}))
		names.WriteString(name + "\x00")
		body.Write(data)
	}
	add("test.tik", []byte("private-ticket"))
	add("test.cert", []byte("private-certificate"))
	info := "<ContentMeta><Type>Application</Type><Id>0x" + tid + "</Id><Version>8</Version>"
	manifest := func(kind, suffix string, raw, data []byte) {
		hash := digest(raw)
		add(hash[:32]+suffix, data)
		info += fmt.Sprintf("<Content><Id>%s</Id><Type>%s</Type><Size>%d</Size><Hash>%s</Hash></Content>", hash[:32], kind, len(raw), hash)
	}
	control := bytes.Repeat([]byte{6}, 4096)
	meta := bytes.Repeat([]byte{9}, 4096)
	manifest("Program", ".ncz", original, payload)
	manifest("Control", ".nca", control, control)
	manifest("Meta", ".cnmt.nca", meta, meta)
	add("test.cnmt.xml", []byte(info+"</ContentMeta>"))
	var out bytes.Buffer
	out.WriteString("PFS0")
	must(binary.Write(&out, order, []uint32{6, uint32(names.Len()), 0}))
	out.Write(directory.Bytes())
	out.Write(names.Bytes())
	out.Write(body.Bytes())
	return out.Bytes(), original
}

type ncaIndex struct {
	Contents      []ncaItem `json:"contents"`
	GameID        string    `json:"gameId"`
	TitleID       string    `json:"titleId"`
	InstalledSize int64     `json:"installedSize"`
	SHA256        string    `json:"sha256"`
	// Missing and false must not compare equal in a rights-sensitive response.
	RequiresRightsCheck *bool `json:"requiresRightsCheck"`
}

func TestDistributionHTTPS(t *testing.T) {
	compressed, original := syntheticNSZ(t)
	for _, sample := range []struct {
		name   string
		data   []byte
		ticket bool
	}{
		{"game.nsp", sampleNSP(), false},
		{"game.nsz", compressed, true},
		// Only change the inert directory entry. The .cert and the other
		// payloads are identical, so neither the extension nor .cert is enough.
		{"upper-case.nsz", bytes.Replace(compressed, []byte("test.tik"), []byte("test.TIK"), 1), true},
		{"no-ticket.nsz", bytes.Replace(compressed, []byte("test.tik"), []byte("test.bin"), 1), false},
	} {
		t.Run(sample.name, func(t *testing.T) {
			v, a := env(t)
			d, device := a.pair()
			server := httptest.NewTLSServer(v.handler())
			defer server.Close()
			raw := sample.data
			upload := "uploads/" + a.post("uploads", M{"name": sample.name, "sha256": digest(raw), "size": len(raw)})["id"].(string)
			a.req("PATCH", upload, raw, 200, "Upload-Offset", "0")
			game := a.post(upload+"/complete", nil)
			if game["verified"] != true {
				t.Fatal("fixture failed package check", game["reason"])
			}
			id := game["id"].(string)
			route := "games/" + id
			idx := route + "/install-index"
			get := func(path string, status int, headers ...string) []byte {
				t.Helper()
				req, err := http.NewRequest("GET", server.URL+"/api/v1/"+path, nil)
				must(err)
				req.Header.Set("Authorization", "Bearer "+d.token)
				for i := 0; i < len(headers); i += 2 {
					req.Header.Set(headers[i], headers[i+1])
				}
				res, err := server.Client().Do(req)
				must(err)
				defer res.Body.Close()
				body, err := io.ReadAll(res.Body)
				must(err)
				if res.StatusCode != status {
					t.Fatalf("unexpected HTTP status %d want %d", res.StatusCode, status)
				}
				if status == 206 && (res.Header.Get("Content-Range") == "" || res.Header.Get("ETag") != req.Header.Get("If-Range") || res.ContentLength != int64(len(body))) {
					t.Fatal("invalid range response")
				}
				for _, marker := range []string{"private-ticket", "private-certificate", "test-only-key-01", "only-in-the-zstd-stream", "NCZSECTN"} {
					if bytes.Contains(body, []byte(marker)) {
						t.Fatal("private marker escaped")
					}
				}
				return body
			}
			guest := &agent{v: v}
			guest.req("GET", idx, nil, 401)
			a.req("GET", idx, nil, 403)
			get(idx, 403)
			a.req("PATCH", route, M{"published": true}, 200)
			var index ncaIndex
			encoded := get(idx, 200)
			must(json.Unmarshal(encoded, &index))
			if index.RequiresRightsCheck == nil || *index.RequiresRightsCheck != sample.ticket {
				t.Fatalf("安装索引必须显式返回 requiresRightsCheck=%t", sample.ticket)
			}
			t.Logf("HTTPS requiresRightsCheck=%t", *index.RequiresRightsCheck)
			if index.GameID != id || index.TitleID != tid || index.SHA256 != digest(raw) || len(index.Contents) != 3 || index.Contents[0].Type != "Meta" {
				t.Fatal("wrong object or ordering")
			}
			total := int64(0)
			var program ncaItem
			for _, entry := range index.Contents {
				total += entry.Size
				data := get(route+"/nca/"+entry.ContentID, 200)
				if digest(data) != entry.SHA256 || int64(len(data)) != entry.Size {
					t.Fatal("wrong NCA stream")
				}
				if entry.Type == "Program" {
					program = entry
					if strings.HasSuffix(sample.name, ".nsz") && !bytes.Equal(data, original) {
						t.Fatal("did not reconstruct the exact original bytes")
					}
				}
			}
			if total != index.InstalledSize {
				t.Fatal("wrong expanded size")
			}
			get(route+"/nca/test.tik", 404)
			get(route+"/nca/"+strings.Repeat("9", 32), 404)
			path := route + "/nca/" + program.ContentID
			tag := "\"" + program.SHA256 + "\""
			get(path, 412, "Range", "bytes=0-15", "If-Range", "\"changed\"")
			get(path, 412, "Range", "bytes=0-15")
			for _, bad := range []string{"bytes=1-0", "bytes=0-4194304", "bytes=0-1,2-3", "bytes=0-", "bytes=-1", "bytes=0-18446744073709551615"} {
				get(path, 416, "Range", bad, "If-Range", tag)
			}
			h := sha256.New()
			for start := int64(0); start < program.Size; start += ncaChunk {
				end := min(start+ncaChunk, program.Size)
				block := get(path, 206, "Range", fmt.Sprintf("bytes=%d-%d", start, end-1), "If-Range", tag)
				if int64(len(block)) != end-start {
					t.Fatal("wrong range length")
				}
				h.Write(block)
			}
			if hex.EncodeToString(h.Sum(nil)) != program.SHA256 {
				t.Fatal("range digest mismatch")
			}
			if strings.HasSuffix(sample.name, ".nsz") {
				cross := get(path, 206, "Range", "bytes=4194299-4194310", "If-Range", tag)
				if !bytes.Equal(cross, original[4194299:4194311]) {
					t.Fatal("range spanning two verified blocks")
				}
			}
			a.req("PATCH", route, M{"published": false}, 200)
			get(path, 403)
			a.req("PATCH", route, M{"published": true}, 200)
			a.req("DELETE", "devices/"+device, nil, 200)
			get(path, 401)
			d, _ = a.pair()
			file := v.path("games", id)
			old, err := os.Stat(file)
			must(err)
			info := inspectPackage(file, "."+strings.ToLower(game["format"].(string)))
			for _, nca := range info.contents {
				if nca.Type == "Program" {
					fileOut, err := os.OpenFile(file, os.O_WRONLY, 0)
					must(err)
					_, err = fileOut.WriteAt([]byte{0x77}, nca.location.start)
					must(err)
					must(fileOut.Close())
				}
			}
			// Stat unchanged: block hashes must still reject bytes changed in place.
			must(os.Chtimes(file, old.ModTime(), old.ModTime()))
			get(path, 409, "Range", "bytes=0-31", "If-Range", tag)
			// A newly created handler rechecks the entire stored package.
			d.req("GET", idx, nil, 409)
			entries, err := os.ReadDir(v.path("games"))
			must(err)
			if len(entries) != 1 {
				t.Fatal("unexpected second package on disk")
			}
		})
	}
}

// Optional local read-only check. No filename, credentials, metadata or bytes
// from the sample are stored in the test database or sent over the network.
func TestDistributionReadOnlySource(t *testing.T) {
	p := os.Getenv("SV_READONLY_PACKAGE")
	if p == "" {
		t.Skip("no explicitly supplied local package")
	}
	f, e := os.Open(p)
	must(e)
	defer f.Close()
	stat, e := f.Stat()
	must(e)
	inspected := scanPackage(f, strings.ToLower(filepath.Ext(p)))
	if !inspected.Verified {
		t.Fatal(inspected.Reason)
	}
	v, a := env(t)
	agent, device := a.pair()
	game := id()
	placeholderHash := digest([]byte("isolated-test"))
	v.exec("INSERT INTO games(id,title,size,sha256,format,published,verified,createdAt) VALUES(?,?,?,?,?,1,1,?)", game, "test", 1, placeholderHash, "NSZ", now())
	// Pass the scanner's actual in-memory metadata through the production
	// response builder. Only a one-byte marker backs this private cache key.
	// Never copy or link the source archive into a served directory.
	marker := v.path("games", game)
	must(os.WriteFile(marker, []byte{0}, 0600))
	markerStat, err := os.Stat(marker)
	must(err)
	dist := &distribution{
		index: map[string]*indexedPackage{game: {inspected, markerStat, placeholderHash}},
		idle:  make(map[string]*nczCursor),
	}
	mux := http.NewServeMux()
	v.route(mux, "GET", "games/{id}/install-index", "device", dist.serve)
	req := httptest.NewRequest("GET", "https://localhost/api/v1/games/"+game+"/install-index", nil)
	req.Header.Set("Authorization", "Bearer "+agent.token)
	result := httptest.NewRecorder()
	mux.ServeHTTP(result, req)
	var idx ncaIndex
	if result.Code != 200 || json.Unmarshal(result.Body.Bytes(), &idx) != nil ||
		idx.RequiresRightsCheck == nil || *idx.RequiresRightsCheck != inspected.includesTicket ||
		idx.InstalledSize != inspected.installedSize || len(idx.Contents) != len(inspected.contents) {
		t.Fatal("原始清单与安装索引不一致，或缺少授权标记")
	}
	if expected := os.Getenv("SV_EXPECT_RIGHTS_CHECK"); expected != "" {
		want, err := strconv.ParseBool(expected)
		if err != nil || want != *idx.RequiresRightsCheck {
			t.Fatal("原件授权标记与预期不一致")
		}
	}
	t.Logf("只读原件扫描与进程内索引响应 requiresRightsCheck=%t", *idx.RequiresRightsCheck)
	pkg := &indexedPackage{inspected, stat, placeholderHash}
	count, compressed := 0, 0
	var bytesSeen int64
	for _, nca := range inspected.contents {
		h := sha256.New()
		if nca.compressed {
			compressed++
		}
		for start := int64(0); start < nca.Size; start += ncaChunk {
			end := min(nca.Size, start+ncaChunk)
			r := httptest.NewRequest("GET", "https://localhost", nil)
			r.Header.Set("Range", fmt.Sprintf("bytes=%d-%d", start, end-1))
			r.Header.Set("If-Range", "\""+nca.SHA256+"\"")
			w := httptest.NewRecorder()
			dist.transfer(&call{vault: v, r: r, w: w, actor: device}, game, pkg, &nca, f)
			if w.Code != 206 || w.Body.Len() != int(end-start) || w.Header().Get("Content-Length") != strconv.FormatInt(end-start, 10) {
				t.Fatal("分块请求失败")
			}
			h.Write(w.Body.Bytes())
			bytesSeen += int64(w.Body.Len())
			count++
		}
		if hex.EncodeToString(h.Sum(nil)) != nca.SHA256 {
			t.Fatal("原始内容的 SHA-256 不符")
		}
	}
	after, e := f.Stat()
	must(e)
	if !sameSource(stat, after) || bytesSeen != inspected.installedSize {
		t.Fatal("源文件属性或总大小变化")
	}
	t.Logf("只读核验 %d 个内容，含 %d 个压缩条目，共 %d 段，%d 字节，逐项 SHA-256 匹配", len(inspected.contents), compressed, count, bytesSeen)
}
