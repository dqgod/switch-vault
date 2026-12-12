package main

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
)

const ncaChunk int64 = 4 << 20

// A verified, 128 GiB title requires at most 1 MiB of chunk digests, plus
// the final short block of each content. Never retain copies of whole packages.
type blockHash struct {
	h    hash.Hash
	used int64
	sums [][sha256.Size]byte
}

func newBlockHash() *blockHash { return &blockHash{h: sha256.New()} }
func (b *blockHash) Write(p []byte) (int, error) {
	n := len(p)
	for len(p) > 0 {
		take := min(ncaChunk-b.used, int64(len(p)))
		b.h.Write(p[:take])
		p = p[take:]
		b.used += take
		if b.used == ncaChunk {
			b.flush()
		}
	}
	return n, nil
}
func (b *blockHash) flush() {
	if b.used == 0 {
		return
	}
	b.sums = append(b.sums, [sha256.Size]byte(b.h.Sum(nil)))
	b.used = 0
	b.h.Reset()
}
func (b *blockHash) finish() [][sha256.Size]byte { b.flush(); return b.sums }

type indexedPackage struct {
	packageInfo
	stat os.FileInfo
	sha  string
}

// Scope caches to this server instance. Only immutable hash-checked metadata
// is shared across devices. At most two idle NCZ decoders survive between ranges.
type distribution struct {
	mu    sync.Mutex
	index map[string]*indexedPackage
	idle  map[string]*nczCursor
}

func (v *vault) distributionRoutes(mux *http.ServeMux) {
	d := &distribution{index: make(map[string]*indexedPackage), idle: make(map[string]*nczCursor)}
	v.route(mux, "GET", "games/{id}/install-index", "device", d.serve)
	v.route(mux, "GET", "games/{id}/nca/{contentId}", "device", d.serve)
}

func sameSource(a, b os.FileInfo) bool {
	return a != nil && b != nil && a.Size() == b.Size() && a.ModTime().Equal(b.ModTime()) && os.SameFile(a, b)
}

func (d *distribution) load(c *call, g M, f *os.File) *indexedPackage {
	id, sha := g["id"].(string), g["sha256"].(string)
	// Coalesce simultaneous scans. The returned descriptor stays read-only.
	defer c.uploadLock("install-" + id)()
	stat, err := f.Stat()
	conflict(err == nil && stat.Mode().IsRegular() && stat.Size() == g["size"].(int64), "服务器游戏包大小已变化")
	d.mu.Lock()
	hit := d.index[id]
	d.mu.Unlock()
	if hit != nil && hit.sha == sha && sameSource(hit.stat, stat) {
		return hit
	}
	acquireScan(c)
	defer func() { <-c.hasher }()
	h := sha256.New()
	_, err = io.Copy(h, f)
	conflict(err == nil && hex.EncodeToString(h.Sum(nil)) == sha, "服务器原包 SHA-256 已变化，请核查原件")
	info := scanPackage(f, "."+strings.ToLower(g["format"].(string)))
	conflict(info.Verified && info.ID == g["titleId"] && int64(info.ContentVersion) == g["contentVersion"].(int64), "安装清单与已上架记录不一致")
	after, err := f.Stat()
	conflict(err == nil && sameSource(stat, after), "校验期间原件已改变，请重试")
	hit = &indexedPackage{info, stat, sha}
	d.mu.Lock()
	if len(d.index) >= 8 {
		for key := range d.index {
			delete(d.index, key)
			break
		}
	}
	d.index[id] = hit
	d.mu.Unlock()
	return hit
}

func acquireScan(c *call) {
	select {
	case c.hasher <- struct{}{}:
	case <-c.r.Context().Done():
		fail(408, "interrupted", "已中断读取")
	}
}

func (c *call) canDistribute(id, sha string) bool {
	return c.num("SELECT count(*) FROM games g,devices d WHERE g.id=? AND g.sha256=? AND g.available=1 AND g.published=1 AND g.verified=1 AND d.id=? AND d.revoked=0", id, sha, c.actor) == 1
}

func (d *distribution) serve(c *call) any {
	id := c.obj()
	cid := c.r.PathValue("contentId")
	if cid != "" {
		need(validID.MatchString(cid))
	}
	g := c.one("SELECT id,format,size,sha256,titleId,contentVersion,published,verified FROM games WHERE id=? AND available=1", id)
	need(g != nil)
	permit(g["published"] == true && g["verified"] == true)
	f, err := os.Open(c.path("games", id))
	need(err == nil)
	defer f.Close()
	p := d.load(c, g, f)
	permit(c.canDistribute(id, p.sha))
	if cid == "" {
		return M{"gameId": id, "titleId": p.ID, "contentVersion": p.ContentVersion, "sha256": p.sha, "size": p.stat.Size(),
			"installedSize": p.installedSize, "chunkSize": ncaChunk, "contents": p.contents, "requiresRightsCheck": p.includesTicket}
	}
	for i := range p.contents {
		item := &p.contents[i]
		if item.ContentID == cid {
			d.transfer(c, id, p, item, f)
			return nil
		}
	}
	fail(404, "missing", "本体中没有这项内容")
	return nil
}

// For solid compression, resume sequentially without expanding from the start
// on each request. A seek backwards or an expired decoder starts a new stream.
type nczCursor struct {
	stream   *nczStream
	src      *os.File
	position int64
	timer    *time.Timer
}

func (x *nczCursor) close() {
	x.stream.Close()
	x.src.Close()
}

func (d *distribution) take(key string, f *os.File, stat os.FileInfo, item *ncaItem, start int64) (*nczCursor, error) {
	d.mu.Lock()
	x := d.idle[key]
	if x != nil {
		delete(d.idle, key)
		x.timer.Stop()
	}
	d.mu.Unlock()
	if x != nil {
		s, err := x.src.Stat()
		if err == nil && sameSource(s, stat) && x.position == start {
			return x, nil
		}
		x.close()
	}
	src, err := os.Open(f.Name())
	if err != nil {
		return nil, err
	}
	s, err := src.Stat()
	if err != nil || !sameSource(s, stat) {
		src.Close()
		return nil, errors.New("原件变化")
	}
	rdr, err := openNCZ(io.NewSectionReader(src, item.location.start, item.location.size), item.Size)
	if err != nil {
		src.Close()
		return nil, err
	}
	return &nczCursor{stream: rdr, src: src}, nil
}

func (d *distribution) release(key string, x *nczCursor) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if old := d.idle[key]; old != nil {
		old.timer.Stop()
		old.close()
	} else if len(d.idle) >= 2 {
		for k, old := range d.idle {
			old.timer.Stop()
			old.close()
			delete(d.idle, k)
			break
		}
	}
	d.idle[key] = x
	x.timer = time.AfterFunc(30*time.Second, func() {
		d.mu.Lock()
		defer d.mu.Unlock()
		if d.idle[key] == x {
			delete(d.idle, key)
			x.close()
		}
	})
}

// Closed intervals are explicit; a mismatched validator must never trigger an
// HTTP 200 full-body fallback that could be appended to an older partial file.
func ncaRange(c *call, item *ncaItem) (int64, int64, int) {
	h := c.w.Header()
	tag := "\"" + item.SHA256 + "\""
	h.Set("ETag", tag)
	h.Set("Accept-Ranges", "bytes")
	r := c.r.Header.Get("Range")
	if r == "" {
		return 0, item.Size, http.StatusOK
	}
	if c.r.Header.Get("If-Range") != tag {
		fail(412, "content_changed", "内容摘要缺失或不匹配，请重新获取索引")
	}
	first, last, ok := strings.Cut(strings.TrimPrefix(r, "bytes="), "-")
	start, e1 := strconv.ParseUint(first, 10, 63)
	end, e2 := strconv.ParseUint(last, 10, 63)
	if len(c.r.Header.Values("Range")) != 1 || !strings.HasPrefix(r, "bytes=") || !ok || e1 != nil || e2 != nil || end < start || int64(end) >= item.Size || int64(end-start) >= ncaChunk {
		h.Set("Content-Range", fmt.Sprintf("bytes */%d", item.Size))
		fail(416, "range", "单次范围应为合法的闭区间且不超过 4 MiB")
	}
	return int64(start), int64(end) + 1, http.StatusPartialContent
}

func (d *distribution) transfer(c *call, id string, p *indexedPackage, item *ncaItem, f *os.File) {
	start, end, status := ncaRange(c, item)
	total := item.Size
	pos := start - start%ncaChunk
	headers := func() {
		h := c.w.Header()
		if status == http.StatusPartialContent {
			h.Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", start, end-1, total))
		}
		h.Set("Content-Type", "application/octet-stream")
		h.Set("Content-Length", strconv.FormatInt(end-start, 10))
		c.w.WriteHeader(status)
	}
	if c.r.Method == http.MethodHead {
		headers()
		return
	}
	acquireScan(c)
	defer func() { <-c.hasher }()
	var source io.Reader = io.NewSectionReader(f, item.location.start+pos, total-pos)
	var cursor *nczCursor
	done := false
	if item.compressed {
		key := c.actor + ":" + id + ":" + p.sha + ":" + item.ContentID
		var err error
		cursor, err = d.take(key, f, p.stat, item, pos)
		conflict(err == nil, "压缩内容暂时无法重建，请核查原件")
		defer func() {
			if done && cursor.position < total && cursor.position == end {
				d.release(key, cursor)
			} else {
				cursor.close()
			}
		}()
		source = cursor.stream
		for cursor.position < pos {
			if c.r.Context().Err() != nil {
				return
			}
			n, e := io.CopyN(io.Discard, source, min(ncaChunk, pos-cursor.position))
			conflict(e == nil, "压缩内容已损坏，无法继续")
			cursor.position += n
		}
	}
	block := make([]byte, min(ncaChunk, total))
	sent := false
	for pos < end {
		if c.r.Context().Err() != nil {
			return
		}
		n := min(ncaChunk, total-pos)
		chunk := block[:n]
		_, err := io.ReadFull(source, chunk)
		if cursor != nil && pos+n == total && err == nil {
			err = cursor.stream.finish()
		}
		if err != nil || sha256.Sum256(chunk) != item.blocks[pos/ncaChunk] {
			if !sent {
				fail(409, "digest", "内容分块 SHA-256 校验失败")
			}
			// After headers have been sent, return a short response. The client
			// detects the promised Content-Length mismatch and retains its last offset.
			return
		}
		if !c.canDistribute(id, p.sha) {
			if !sent {
				fail(403, "forbidden", "设备授权或上架状态已变更")
			}
			return
		}
		if !sent {
			headers()
			sent = true
		}
		if _, e := c.w.Write(chunk[max(start-pos, 0):min(n, end-pos)]); e != nil {
			return
		}
		pos += n
		if cursor != nil {
			cursor.position = pos
		}
	}
	done = true
}
