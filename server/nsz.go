package main

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"encoding/binary"
	"errors"
	"io"

	"github.com/klauspost/compress/zstd"
)

// Only the original NCA byte stream is exposed to the caller. Section tables
// are not part of this stream and must never be sent, logged or persisted.
type nczStream struct {
	io.Reader
	decoder *zstd.Decoder
}

func (s *nczStream) Close() { s.decoder.Close() }

func openNCZ(src io.Reader, total int64) (*nczStream, error) {
	const header = 16384
	var prefix [header]byte
	if _, e := io.ReadFull(src, prefix[:]); e != nil {
		return nil, errors.New("NCZ 头不完整")
	}
	var table [16]byte
	if _, e := io.ReadFull(src, table[:]); e != nil || string(table[:8]) != "NCZSECTN" {
		return nil, errors.New("找不到 NCZ 段表")
	}
	le := binary.LittleEndian
	count := le.Uint64(table[8:])
	if count == 0 || count > 4096 {
		return nil, errors.New("NCZ 段数不合法")
	}
	sections := make([][64]byte, count)
	defer clear(sections)
	end := int64(header)
	for i := range sections {
		r := sections[i][:]
		if _, e := io.ReadFull(src, r); e != nil {
			return nil, errors.New("NCZ 段表不完整")
		}
		off, size := int64(le.Uint64(r)), int64(le.Uint64(r[8:]))
		if off != end || off%16 != 0 || size <= 0 || size > total-off {
			return nil, errors.New("NCZ 段边界与清单不匹配")
		}
		end += size
	}
	if end != total {
		return nil, errors.New("解压后长度与清单不符")
	}
	dec, e := zstd.NewReader(src, zstd.WithDecoderConcurrency(1), zstd.WithDecoderMaxWindow(128<<20), zstd.WithDecoderLowmem(true))
	if e != nil {
		return nil, errors.New("压缩流无法打开")
	}
	readers := []io.Reader{bytes.NewReader(prefix[:])}
	for i := range sections {
		r := sections[i][:]
		off, size, kind := le.Uint64(r), int64(le.Uint64(r[8:])), le.Uint64(r[16:])
		var stream io.Reader = dec
		switch kind {
		case 1:
			// This region is already in its original NCA representation.
		case 3, 4:
			block, e := aes.NewCipher(r[32:48])
			if e != nil {
				dec.Close()
				return nil, errors.New("NCZ 参数有误")
			}
			var counter [16]byte
			copy(counter[:8], r[48:56])
			binary.BigEndian.PutUint64(counter[8:], off/16)
			stream = &cipher.StreamReader{S: cipher.NewCTR(block, counter[:]), R: dec}
		default:
			dec.Close()
			return nil, errors.New("暂不支持此 NCZ 分段类型")
		}
		readers = append(readers, io.LimitReader(stream, size))
	}
	return &nczStream{Reader: io.MultiReader(readers...), decoder: dec}, nil
}
func (s *nczStream) finish() error {
	var extra [1]byte
	if n, e := s.decoder.Read(extra[:]); n != 0 || e != io.EOF {
		return errors.New("NCZ 流超出声明大小或损坏")
	}
	return nil
}

// Verify one complete original content stream before publishing any block.
func hashNCZ(src io.Reader, total int64, hash io.Writer) error {
	s, err := openNCZ(src, total)
	if err != nil {
		return err
	}
	defer s.Close()
	if n, err := io.Copy(hash, s); err != nil || n != total {
		return errors.New("NCZ 流不完整或不是支持的连续压缩格式")
	}
	return s.finish()
}
