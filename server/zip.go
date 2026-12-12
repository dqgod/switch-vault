package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"os"
	"path"
	"regexp"
	"slices"
	"sort"
	"strings"
	"unicode"
	"unicode/utf8"
)

const (
	zipMaxPacked    = 512 << 20
	zipMaxExtracted = 1 << 30
	zipMaxManifest  = 2 << 20
	zipMaxNodes     = 10000
	zipManifest     = "manifest.json"
	zipFormat       = "switch-vault-save"
)

type Manifest struct {
	Format        string     `json:"format"`
	FormatVersion int        `json:"formatVersion"`
	TitleID       string     `json:"titleId"`
	SaveType      string     `json:"saveType"`
	GameVersion   *string    `json:"gameVersion"`
	Note          string     `json:"note"`
	EmptyDirs     []string   `json:"emptyDirs"`
	Files         []SaveFile `json:"files"`
}
type SaveFile struct {
	Path   string `json:"path"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256"`
}

var zipTitle = regexp.MustCompile("^[0-9A-F]{16}$")
var zipDevice = regexp.MustCompile(`(?i)^(con|prn|aux|nul|com[1-9¹²³]|lpt[1-9¹²³])(\.|$)`)

// Reject oversized central directories before archive/zip allocates file entries.
// All supported sizes and counts fit ZIP32. Multi-volume and ZIP64 are disallowed.
func zipReader(f *os.File) (*zip.Reader, error) {
	info, err := f.Stat()
	if err != nil || !info.Mode().IsRegular() || info.Size() < 22 || info.Size() > zipMaxPacked {
		return nil, errors.New("存档 ZIP 无效或超过 512 MiB")
	}
	trailer := make([]byte, min(info.Size(), 65535+22))
	if _, err = f.ReadAt(trailer, info.Size()-int64(len(trailer))); err != nil {
		return nil, errors.New("无法读取 ZIP 目录")
	}
	idx := bytes.LastIndex(trailer, []byte("PK\x05\x06"))
	if idx < 0 || len(trailer)-idx < 22 {
		return nil, errors.New("ZIP 结束记录缺失")
	}
	e := trailer[idx:]
	order := binary.LittleEndian
	count := int(order.Uint16(e[10:]))
	offset := int64(order.Uint32(e[16:]))
	size := int64(order.Uint32(e[12:]))
	if count == 0 || count > zipMaxNodes+2 || size > 16<<20 {
		return nil, errors.New("ZIP 目录为空、过大或条目超过 10000")
	}
	if order.Uint32(e) != 0x06054b50 || order.Uint32(e[4:]) != 0 || int(order.Uint16(e[8:])) != count ||
		len(e) != 22+int(order.Uint16(e[20:])) || offset+size+int64(len(e)) != info.Size() {
		return nil, errors.New("ZIP 目录损坏，或使用了不支持的分卷或 ZIP64 格式")
	}
	// Count actual records independently. A forged EOCD count alone must not bypass the cap.
	var record [46]byte
	type span struct{ start, end int64 }
	dataEnd := offset
	regions := make([]span, 0, count)
	end := offset + size
	for range count {
		if _, err = f.ReadAt(record[:], offset); err != nil || order.Uint32(record[:]) != 0x02014b50 {
			return nil, errors.New("ZIP 中央目录损坏")
		}
		// Both readers must agree on the entry. Reject ambiguous names, flags
		// and compression methods even when the central directory alone looks safe.
		local := int64(order.Uint32(record[42:]))
		n := int64(order.Uint16(record[28:]))
		var head [30]byte
		if _, err = f.ReadAt(head[:], local); err != nil || order.Uint32(head[:]) != 0x04034b50 ||
			n == 0 || n > 626 || int64(order.Uint16(head[26:])) != n || !bytes.Equal(record[8:12], head[6:10]) {
			return nil, errors.New("ZIP 本地文件头损坏或与中央目录不符")
		}
		name, localName := make([]byte, n), make([]byte, n)
		_, e1 := f.ReadAt(name, offset+46)
		_, e2 := f.ReadAt(localName, local+30)
		if e1 != nil || e2 != nil || !bytes.Equal(name, localName) {
			return nil, errors.New("ZIP 中同一条目的文件名不一致")
		}
		payloadEnd := local + 30 + n + int64(order.Uint16(head[28:])) + int64(order.Uint32(record[20:]))
		if payloadEnd > dataEnd || (head[6]&8 == 0 && !bytes.Equal(record[16:28], head[14:26])) {
			return nil, errors.New("ZIP 数据范围或校验信息异常")
		}
		regions = append(regions, span{local, payloadEnd})
		offset += 46 + n + int64(order.Uint16(record[30:])) + int64(order.Uint16(record[32:]))
	}
	if offset != end {
		return nil, errors.New("ZIP 条目数量不符")
	}
	sort.Slice(regions, func(i, j int) bool { return regions[i].start < regions[j].start })
	for i := 1; i < len(regions); i++ {
		if regions[i-1].end > regions[i].start {
			return nil, errors.New("ZIP 中的文件数据互相重叠")
		}
	}
	z, err := zip.NewReader(f, info.Size())
	if err != nil || len(z.File) != count {
		return nil, errors.New("ZIP 结构或路径无效")
	}
	return z, nil
}

func zipPathOK(p string) bool {
	if len(p) == 0 || len(p) > 620 || !utf8.ValidString(p) || strings.Count(p, "/") >= 24 ||
		strings.ContainsAny(p, "\\:*?\"<>|") || strings.IndexFunc(p, unicode.IsControl) != -1 {
		return false
	}
	for component := range strings.SplitSeq(p, "/") {
		if component == "" || len(component) > 240 || strings.HasSuffix(component, ".") || strings.HasSuffix(component, " ") || zipDevice.MatchString(component) {
			return false
		}
	}
	return true
}

// Validate all parent directories as well as explicit nodes, independent of ZIP order.
type zipNode struct {
	spelling                string
	dir, explicit, hasChild bool
}
type zipIndex map[string]zipNode

func (index zipIndex) add(p string, dir bool) error {
	if !zipPathOK(p) {
		return errors.New("存档路径越界、过长或含无效字符")
	}
	explicit := true
	for p != "." {
		key := strings.ToUpper(p)
		n, found := index[key]
		if found && (n.spelling != p || n.dir != dir || (explicit && n.explicit)) {
			return errors.New("存档路径重复、大小写冲突或文件与目录同名")
		}
		index[key] = zipNode{p, dir, n.explicit || explicit, n.hasChild || !explicit}
		if len(index) > zipMaxNodes {
			return errors.New("存档含隐式目录在内超过 10000 个条目")
		}
		explicit = false
		dir = true
		p = path.Dir(p)
	}
	return nil
}

func zipCopy(entry *zip.File, target io.Writer, limit int64) (int64, error) {
	if entry.UncompressedSize64 > uint64(limit) {
		return 0, errors.New("ZIP 单项或解压总量超限")
	}
	r, err := entry.Open()
	if err != nil {
		return 0, errors.New("ZIP 条目无法打开")
	}
	defer r.Close()
	crc := crc32.NewIEEE()
	n, err := io.Copy(io.MultiWriter(crc, target), io.LimitReader(r, limit+1))
	if err != nil || uint64(n) != entry.UncompressedSize64 || n > limit || crc.Sum32() != entry.CRC32 {
		return 0, errors.New("ZIP 解压、大小或 CRC 校验失败")
	}
	return n, nil
}

// A duplicate or differently cased key must never mean different things to the
// Go server and the C++ client. The schema has exactly two object types.
func zipSchema(d *json.Decoder, depth int, field string) error {
	t, err := d.Token()
	if err != nil || depth > 6 || (t == nil && field != "gameVersion") {
		return errors.New("清单格式无效")
	}
	if t != json.Delim('{') && t != json.Delim('[') {
		return nil
	}
	seen := map[string]bool{}
	for d.More() {
		child := ""
		if t == json.Delim('{') {
			k, e := d.Token()
			name, ok := k.(string)
			allowed := []string{"path", "size", "sha256"}
			if depth == 0 {
				allowed = []string{"format", "formatVersion", "titleId", "saveType", "gameVersion", "note", "files", "emptyDirs"}
			}
			if e != nil || !ok || seen[name] || !slices.Contains(allowed, name) {
				return errors.New("清单字段重复或未知")
			}
			seen[name] = true
			child = name
		}
		if err = zipSchema(d, depth+1, child); err != nil {
			return err
		}
	}
	if t == json.Delim('{') && depth > 0 && len(seen) != 3 {
		return errors.New("清单缺少文件属性")
	}
	_, err = d.Token()
	return err
}
func zipMetadata(m Manifest) error {
	if m.Format != zipFormat || m.FormatVersion != 1 {
		return errors.New("不是受支持的 Switch Vault v1 存档")
	}
	if !zipTitle.MatchString(m.TitleID) || m.SaveType != "account" {
		return errors.New("Title ID 必须为 16 位大写十六进制，且仅支持账户存档")
	}
	if utf8.RuneCountInString(m.Note) > 1024 || strings.ContainsRune(m.Note, 0) || (m.GameVersion != nil && (len(*m.GameVersion) > 128 || strings.IndexFunc(*m.GameVersion, unicode.IsControl) >= 0)) {
		return errors.New("存档备注或游戏版本无效")
	}
	return nil
}
func inspectZip(name string) (Manifest, bool, error) {
	f, err := os.Open(name)
	if err != nil {
		return Manifest{}, false, errors.New("无法读取待检查的 ZIP")
	}
	defer f.Close()
	z, err := zipReader(f)
	if err != nil {
		return Manifest{}, false, err
	}
	return zipScan(z)
}

func zipScan(z *zip.Reader) (Manifest, bool, error) {
	actual := Manifest{Format: zipFormat, FormatVersion: 1, SaveType: "account", Files: []SaveFile{}, EmptyDirs: []string{}}
	index := zipIndex{}
	var meta *zip.File
	for _, entry := range z.File {
		root, _, _ := strings.Cut(entry.Name, "/")
		if strings.EqualFold(root, zipManifest) {
			if entry.Name != zipManifest || meta != nil {
				return Manifest{}, false, errors.New("清单名称异常或重复")
			}
			meta = entry
		}
	}
	remaining := int64(zipMaxExtracted)
	rootSeen := false
	for _, entry := range z.File {
		folder := strings.HasSuffix(entry.Name, "/")
		if entry.Flags&1 != 0 || (entry.Method != zip.Store && entry.Method != zip.Deflate) ||
			entry.Mode().IsDir() != folder || (!entry.Mode().IsRegular() && !entry.Mode().IsDir()) ||
			entry.Mode()&os.ModeSymlink != 0 || (folder && (entry.UncompressedSize64 != 0 || entry.CRC32 != 0)) {
			return Manifest{}, false, errors.New("拒绝链接、特殊文件、加密包或无效的压缩格式")
		}
		if entry == meta {
			continue
		}
		p := entry.Name
		if meta != nil {
			if p == "save/" && !rootSeen {
				rootSeen = true
				continue
			}
			if !strings.HasPrefix(p, "save/") {
				return Manifest{}, false, errors.New("v1 存档文件必须位于 save/ 中")
			}
			p = strings.TrimPrefix(p, "save/")
		}
		p = strings.TrimSuffix(p, "/")
		if err := index.add(p, folder); err != nil {
			return Manifest{}, false, err
		}
		if folder {
			continue
		}
		h := sha256.New()
		n, err := zipCopy(entry, h, remaining)
		if err != nil {
			return Manifest{}, false, err
		}
		remaining -= n
		actual.Files = append(actual.Files, SaveFile{p, n, hex.EncodeToString(h.Sum(nil))})
	}
	if len(actual.Files) == 0 {
		return Manifest{}, false, errors.New("存档未包含文件")
	}
	for _, node := range index {
		if node.dir && !node.hasChild {
			actual.EmptyDirs = append(actual.EmptyDirs, node.spelling)
		}
	}
	sort.Strings(actual.EmptyDirs)
	sort.Slice(actual.Files, func(i, j int) bool { return actual.Files[i].Path < actual.Files[j].Path })
	if meta == nil {
		if b, err := json.Marshal(actual); err != nil || len(b) > zipMaxManifest-8192 {
			return Manifest{}, false, errors.New("外部档案目录过大，无法转换为 v1")
		}
		return actual, true, nil
	}
	var body bytes.Buffer
	if _, err := zipCopy(meta, &body, zipMaxManifest); err != nil {
		return Manifest{}, false, fmt.Errorf("清单损坏或超过 2 MiB，%w", err)
	}
	var declared Manifest
	data := body.Bytes()
	if !utf8.Valid(data) || zipSchema(json.NewDecoder(bytes.NewReader(data)), 0, "") != nil || json.Unmarshal(data, &declared) != nil || declared.EmptyDirs == nil {
		return Manifest{}, false, errors.New("manifest.json 格式错误或字段缺失")
	}
	if err := zipMetadata(declared); err != nil {
		return Manifest{}, false, err
	}
	for i := range declared.Files {
		declared.Files[i].SHA256 = strings.ToLower(declared.Files[i].SHA256)
	}
	sort.Slice(declared.Files, func(i, j int) bool { return declared.Files[i].Path < declared.Files[j].Path })
	sort.Strings(declared.EmptyDirs)
	if !slices.Equal(declared.Files, actual.Files) || !slices.Equal(declared.EmptyDirs, actual.EmptyDirs) {
		return Manifest{}, false, errors.New("清单与文件路径、大小、SHA-256 或空目录不符")
	}
	return declared, false, nil
}

// Normalize only a validated external archive. Never overwrite an existing path.
// Recheck the exact bytes we publish, including files changed since preview.
func normalizeZip(src, dst string, m Manifest) error {
	f, err := os.Open(src)
	if err != nil {
		return errors.New("外部存档无法读取")
	}
	defer f.Close()
	z, err := zipReader(f)
	if err != nil {
		return err
	}
	original, external, err := zipScan(z)
	if err != nil {
		return err
	}
	if !external {
		return errors.New("仅接受外部存档转换")
	}
	if m.Files != nil && (!slices.Equal(m.Files, original.Files) || !slices.Equal(m.EmptyDirs, original.EmptyDirs)) {
		return errors.New("存档与预览内容不符，请重新选择")
	}
	original.TitleID, original.Note, original.GameVersion = m.TitleID, m.Note, m.GameVersion
	if err = zipMetadata(original); err != nil {
		return err
	}
	data, err := json.Marshal(original)
	if err != nil || len(data) > zipMaxManifest {
		return errors.New("转换后的存档清单过大")
	}
	file, err := os.OpenFile(dst, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return errors.New("无法新建归档，请检查目标存储")
	}
	keep := false
	defer func() {
		file.Close()
		if !keep {
			os.Remove(dst)
		}
	}()
	w := zip.NewWriter(file)
	header, err := w.Create(zipManifest)
	if err != nil {
		return err
	}
	if _, err = header.Write(data); err != nil {
		return err
	}
	// Omit explicit non-empty directories. The client recreates each parent.
	for _, p := range original.EmptyDirs {
		if _, err = w.Create("save/" + p + "/"); err != nil {
			return err
		}
	}
	remaining := int64(zipMaxExtracted)
	for _, entry := range z.File {
		if entry.Mode().IsDir() {
			continue
		}
		part, e := w.Create("save/" + entry.Name)
		if e != nil {
			return e
		}
		n, e := zipCopy(entry, part, remaining)
		if e != nil {
			return e
		}
		remaining -= n
	}
	if err = w.Close(); err != nil {
		return err
	}
	if err = file.Sync(); err != nil {
		return err
	}
	if err = file.Close(); err != nil {
		return err
	}
	if _, _, err = inspectZip(dst); err != nil {
		return err
	}
	keep = true
	return nil
}
