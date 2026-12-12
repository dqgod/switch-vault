package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/xml"
	"fmt"
	"io"
	"os"
	"sort"
	"strings"
)

type packageInfo struct {
	ID, Version    string
	ContentVersion uint32
	Verified       bool
	Reason         string
	contents       []ncaItem
	installedSize  int64
	includesTicket bool
}

// Only the four public fields may be shared with the selected device.
type ncaItem struct {
	ContentID  string `json:"contentId"`
	Type       string `json:"type"`
	Size       int64  `json:"size"`
	SHA256     string `json:"sha256"`
	location   member
	compressed bool
	blocks     [][sha256.Size]byte
}
type cnmtXML struct {
	XMLName xml.Name `xml:"ContentMeta"`
	ID      string   `xml:"Id"`
	Type    string
	Version uint32
	Files   []struct {
		ID         string `xml:"Id"`
		Type, Hash string
		Size       int64
	} `xml:"Content"`
}
type member struct{ start, size int64 }

// 通过 PFS0 边界、清单、内容寻址和逐文件摘要核对可分发性。
// 安装前仍需主机验证二进制 CNMT、权限与目标系统兼容性。
func inspectPackage(path, ext string) packageInfo {
	f, e := os.Open(path)
	must(e)
	defer f.Close()
	return scanPackage(f, ext)
}

func scanPackage(f *os.File, ext string) packageInfo {
	reject := func(s string) packageInfo { return packageInfo{Reason: s} }
	if ext != ".nsp" && ext != ".nsz" {
		return reject("仅供传输测试，不允许上架")
	}
	s, e := f.Stat()
	must(e)
	var hdr [16]byte
	if _, e := f.ReadAt(hdr[:], 0); e != nil || string(hdr[:4]) != "PFS0" {
		return reject("无法识别 NSP 的 PFS0 文件头")
	}
	le := binary.LittleEndian
	count := int(le.Uint32(hdr[4:8]))
	names := int(le.Uint32(hdr[8:12]))
	if count < 2 || count > 4096 || names <= 0 || names > 1<<20 {
		return reject("PFS0 目录大小无效")
	}
	table := make([]byte, 24*count+names)
	if _, e := f.ReadAt(table, 16); e != nil {
		return reject("PFS0 目录不完整")
	}
	files := map[string]member{}
	start := int64(len(table) + 16)
	seen := map[string]bool{}
	var manifest []byte
	for i := 0; i < count; i++ {
		row := table[i*24:]
		offset := int64(le.Uint64(row))
		length := int64(le.Uint64(row[8:]))
		at := int(le.Uint32(row[16:]))
		if at >= names || offset < 0 || length <= 0 || offset > s.Size()-start || length > s.Size()-start-offset {
			return reject("包内文件位置或大小无效")
		}
		raw := table[24*count+at:]
		z := bytes.IndexByte(raw, 0)
		if z <= 0 || z > 255 {
			return reject("包内名称无效")
		}
		name := strings.ToLower(string(raw[:z]))
		if seen[name] || strings.ContainsAny(name, "/\\:") || strings.Contains(name, "..") {
			return reject("包内文件名冲突")
		}
		seen[name] = true
		mem := member{start + offset, length}
		for _, old := range files {
			if mem.start < old.start+old.size && mem.start+length > old.start {
				return reject("包内文件范围重叠")
			}
		}
		files[name] = mem
		if strings.HasSuffix(name, ".cnmt.xml") {
			if manifest != nil || length > 2<<20 {
				return reject("只支持单一本体清单")
			}
			manifest = make([]byte, length)
			_, e = f.ReadAt(manifest, mem.start)
			must(e)
		}
	}
	if manifest == nil {
		return reject("缺少可核对的 .cnmt.xml 本体清单，暂留待核验")
	}
	var meta cnmtXML
	if xml.Unmarshal(manifest, &meta) != nil || meta.Type != "Application" {
		return reject("清单无效或不是本体")
	}
	if len(meta.Files) < 3 || len(meta.Files) > 512 {
		return reject("仅支持含 3 到 512 条内容的单一本体")
	}
	tid := strings.ToUpper(strings.TrimPrefix(strings.ToLower(meta.ID), "0x"))
	if !validTitle.MatchString(tid) || !strings.HasPrefix(tid, "01") || !strings.HasSuffix(tid, "000") {
		return reject("本体 Title ID 无效")
	}
	types := map[string]int{}
	var contents []ncaItem
	ids := map[string]bool{}
	var expanded int64
	for _, item := range meta.Files {
		hash := strings.ToLower(item.Hash)
		cid := strings.ToLower(item.ID)
		switch item.Type {
		case "Meta", "Program", "Control", "Data", "Manual", "HtmlDocument", "LegalInformation":
		default:
			return reject("清单含未知内容类型")
		}
		if !validHash.MatchString(hash) || !validID.MatchString(cid) || !strings.HasPrefix(hash, cid) || ids[cid] {
			return reject("内容 ID 与摘要不一致")
		}
		ids[cid] = true
		name := cid + ".nca"
		if item.Type == "Meta" {
			name = cid + ".cnmt.nca"
		}
		x, ok := files[name]
		compressed := false
		if !ok && ext == ".nsz" && item.Type != "Meta" {
			name = cid + ".ncz"
			x, ok = files[name]
			compressed = true
		}
		if !ok || (!compressed && x.size != item.Size) || x.size < 0xc00 || item.Size < 0xc00 || item.Size > (128<<30)-expanded {
			return reject("清单内容缺失或大小不符")
		}
		expanded += item.Size
		h := sha256.New()
		blocks := newBlockHash()
		w := io.MultiWriter(h, blocks)
		segment := io.NewSectionReader(f, x.start, x.size)
		if compressed {
			if e = hashNCZ(segment, item.Size, w); e != nil {
				return reject(e.Error())
			}
		} else {
			if n, err := io.Copy(w, segment); err != nil || n != item.Size {
				return reject("原始内容长度不符")
			}
		}
		if hex.EncodeToString(h.Sum(nil)) != hash {
			return reject("包内 NCA 摘要不符")
		}
		delete(files, name)
		contents = append(contents, ncaItem{ContentID: cid, Type: item.Type, Size: item.Size, SHA256: hash, location: x, compressed: compressed, blocks: blocks.finish()})
		types[item.Type]++
	}
	hasTicket := false
	for name := range files {
		if strings.HasSuffix(name, ".tik") {
			hasTicket = true
		}
		if strings.HasSuffix(name, ".nca") || strings.HasSuffix(name, ".ncz") {
			return reject("存在未声明内容")
		}
	}
	if types["Meta"] != 1 || types["Program"] < 1 || types["Control"] < 1 {
		return reject("缺少本体程序、控制信息或元数据")
	}
	sort.SliceStable(contents, func(i, j int) bool { return contents[i].Type == "Meta" && contents[j].Type != "Meta" })
	return packageInfo{ID: tid, Version: fmt.Sprint(meta.Version), ContentVersion: meta.Version, Verified: true, Reason: "已核对包内清单和内容摘要，安装兼容性需由主机确认", contents: contents, installedSize: expanded, includesTicket: hasTicket}
}
