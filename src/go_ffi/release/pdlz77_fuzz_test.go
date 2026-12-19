//go:build 386 || arm.7 || amd64 || arm64 || loong64 || ppc64le || riscv64 || s390x

package palmdoc_test

import (
	"bytes"
	"testing"

	palmdoc "github.com/dnomd343/palmdoc-lz77/src/go_ffi/release"
)

func FuzzCompression(f *testing.F) {
	f.Add([]byte{}, uint8(0))
	f.Add([]byte{0, 1, 8, 9, 127, 128, 255, ' ', 'A'}, uint8(1))
	f.Add(bytes.Repeat([]byte{255}, 2050), uint8(7))
	for _, distance := range []int{2046, 2047, 2048} {
		prefix := make([]byte, distance)
		for i := range prefix {
			prefix[i] = byte(i*31 + i/256)
		}
		f.Add(bytes.Repeat(prefix, 3), uint8(distance))
	}
	// 58,252 and 58,253 straddle Best's 16-bit cost-table threshold.
	pattern := bytes.Repeat([]byte("PalmDOC \x00\x01\xff ABC"), 4674)
	f.Add(pattern[:58252], uint8(14))
	f.Add(pattern[:58253], uint8(15))
	f.Fuzz(func(t *testing.T, data []byte, alignment uint8) {
		if len(data) > 128<<10 {
			t.Skip()
		}
		offset := int(alignment & 15)
		src := make([]byte, offset+len(data))[offset:]
		copy(src, data)
		for _, level := range []palmdoc.Level{palmdoc.Fast, palmdoc.Balanced, palmdoc.Best} {
			compressor, err := palmdoc.NewCompressor(level)
			if err != nil {
				t.Fatal(err)
			}
			bound, err := palmdoc.CompressBound(level, len(data))
			if err != nil {
				t.Fatal(err)
			}
			dst, check := guardedOutput(t, bound, 15-offset)
			n, err := compressor.CompressInto(dst, src)
			check()
			if err != nil || n < 0 || n > len(dst) {
				t.Fatalf("level %d: CompressInto returned %d, %v", level, n, err)
			}
			decoded, err := decodeReference(dst[:n])
			if err != nil || !bytes.Equal(data, decoded) {
				t.Fatalf("level %d: reference decoder got %d bytes, %v, want %d", level, len(decoded), err, len(data))
			}
		}
		if !bytes.Equal(data, src) {
			t.Fatal("compression modified its input")
		}
	})
}

func FuzzDecompression(f *testing.F) {
	for _, seed := range [][]byte{
		{},
		{0, 9, 127, 192, 255},
		{8, 0, 1, 2, 3, 4, 5, 6, 7},
		{3, 1},
		{0x80},
		{0x80, 0},
		{0x80, 8},
		{'a', 0x80, 15},
		{'a', 'b', 0x80, 23},
		{'a', 'b', 'c', 0x80, 31},
		{'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 0x80, 87},
	} {
		f.Add(seed, uint8(len(seed)))
	}
	f.Fuzz(func(t *testing.T, data []byte, alignment uint8) {
		if len(data) > 16<<10 {
			t.Skip()
		}
		want, wantErr := decodeReference(data)
		offset := int(alignment & 15)
		src := make([]byte, offset+len(data))[offset:]
		copy(src, data)
		bound, err := palmdoc.DecompressBound(len(data))
		if err != nil {
			t.Fatal(err)
		}
		dst, check := guardedOutput(t, bound, 15-offset)
		n, err := palmdoc.DecompressInto(dst, src)
		check()
		if err != wantErr {
			t.Fatalf("decoder error: got %v, want %v", err, wantErr)
		}
		if err == nil && (n != len(want) || !bytes.Equal(dst[:n], want)) {
			t.Fatalf("decoder output: got %d bytes, want %d", n, len(want))
		}
		if err != nil && n != 0 {
			t.Fatalf("decoder returned %d bytes with error %v", n, err)
		}
		if !bytes.Equal(data, src) {
			t.Fatal("decompression modified its input")
		}
	})
}

func guardedOutput(t *testing.T, size, offset int) ([]byte, func()) {
	t.Helper()
	const guardSize = 16
	const marker = 0xa5
	start := guardSize + offset
	end := start + size
	storage := bytes.Repeat([]byte{marker}, end+guardSize)
	return storage[start:end:end], func() {
		t.Helper()
		for _, guard := range [][]byte{storage[:start], storage[end:]} {
			for _, value := range guard {
				if value != marker {
					t.Fatal("output guard overwritten")
				}
			}
		}
	}
}

// decodeReference interprets PalmDOC tokens one at a time, including overlapping copies.
func decodeReference(src []byte) ([]byte, error) {
	var dst []byte
	for len(src) > 0 {
		token := src[0]
		src = src[1:]
		switch {
		case token == 0 || (token >= 9 && token < 128):
			dst = append(dst, token)
		case token < 9:
			n := int(token)
			if n > len(src) {
				return nil, palmdoc.ErrTruncatedLiteral
			}
			dst = append(dst, src[:n]...)
			src = src[n:]
		case token >= 192:
			dst = append(dst, ' ', token^128)
		default:
			if len(src) == 0 {
				return nil, palmdoc.ErrTruncatedRef
			}
			code := int(token&63)<<8 | int(src[0])
			src = src[1:]
			distance := code >> 3
			if distance == 0 || distance > len(dst) {
				return nil, palmdoc.ErrInvalidDistance
			}
			for i := 0; i < 3+(code&7); i++ {
				dst = append(dst, dst[len(dst)-distance])
			}
		}
	}
	return dst, nil
}
