package main

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"encoding/binary"
	"github.com/klauspost/compress/zstd"
	"testing"
)

func TestNCZBoundedStream(t *testing.T) {
	const header = 16384
	const length = 65536
	z, e := zstd.NewWriter(nil, zstd.WithEncoderConcurrency(1))
	must(e)
	defer z.Close()
	body := bytes.Repeat([]byte{0xa5}, length)
	test := func(mode byte) []byte {
		raw := make([]byte, header+80)
		copy(raw[header:], "NCZSECTN")
		raw[header+8] = 1
		binary.LittleEndian.PutUint64(raw[header+16:], header)
		binary.LittleEndian.PutUint64(raw[header+24:], length)
		raw[header+32] = mode
		return z.EncodeAll(body, raw)
	}
	for _, mode := range []byte{1, 3, 4} {
		input := test(mode)
		var out bytes.Buffer
		if err := hashNCZ(bytes.NewReader(input), header+length, &out); err != nil {
			t.Fatal(err)
		}
		actual := out.Bytes()[header:]
		if mode != 1 {
			block, e := aes.NewCipher(make([]byte, 16))
			must(e)
			var counter [16]byte
			binary.BigEndian.PutUint64(counter[8:], header/16)
			cipher.NewCTR(block, counter[:]).XORKeyStream(actual, actual)
		}
		if !bytes.Equal(actual, body) {
			t.Fatal("摘要输入内容不符")
		}
	}
	for _, bad := range [][]byte{test(5), test(1)[:header+80], test(3)[:header+6]} {
		if hashNCZ(bytes.NewReader(bad), header+length, &bytes.Buffer{}) == nil {
			t.Fatal("损坏包被接受")
		}
	}
	if hashNCZ(bytes.NewReader(test(1)), header+length-1, &bytes.Buffer{}) == nil {
		t.Fatal("越界")
	}
}
