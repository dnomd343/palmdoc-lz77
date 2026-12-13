//go:build amd64 || arm64 || loong64 || ppc64le || riscv64 || s390x

package palmdoc_test

import (
	"bytes"
	"errors"
	"testing"

	palmdoc "github.com/dnomd343/palmdoc-lz77/src/go_ffi/release"
)

func TestCompression(t *testing.T) {
	inputs := [][]byte{
		nil,
		[]byte("a A"),
		{0, 1, 2, 128, 255, 7, 8, 127, 32},
		bytes.Repeat([]byte("PalmDOC \x00\x01\xff ABC"), 4096),
		bytes.Repeat([]byte{255}, 2049),
	}
	for _, level := range []palmdoc.Level{palmdoc.Fast, palmdoc.Balanced, palmdoc.Best} {
		compressor, err := palmdoc.NewCompressor(level)
		if err != nil {
			t.Fatal(err)
		}
		for i, input := range inputs {
			bound, err := palmdoc.CompressBound(level, len(input))
			if err != nil {
				t.Fatal(err)
			}
			packed := make([]byte, bound)
			n, err := compressor.CompressInto(packed, input)
			if err != nil {
				t.Fatalf("level %d input %d: %v", level, i, err)
			}
			if i == 1 && !bytes.Equal(packed[:n], []byte{'a', 0xc1}) {
				t.Fatalf("level %d token encoding: %x", level, packed[:n])
			}
			bound, err = palmdoc.DecompressBound(n)
			if err != nil {
				t.Fatal(err)
			}
			output := make([]byte, bound)
			size, err := palmdoc.DecompressInto(output, packed[:n])
			if err != nil || !bytes.Equal(output[:size], input) {
				t.Fatalf("level %d input %d: round trip got %d bytes, %v", level, i, size, err)
			}
		}
	}
}

func TestInvalidInputs(t *testing.T) {
	for _, tc := range []struct {
		input []byte
		want  error
	}{
		{[]byte{3, 1}, palmdoc.ErrTruncatedLiteral},
		{[]byte{0x80}, palmdoc.ErrTruncatedRef},
		{[]byte{0x80, 0}, palmdoc.ErrInvalidDistance},
		{[]byte{0x80, 8}, palmdoc.ErrInvalidDistance},
	} {
		_, err := palmdoc.DecompressInto(make([]byte, 5*len(tc.input)), tc.input)
		if !errors.Is(err, tc.want) {
			t.Errorf("stream %x: got %v, want %v", tc.input, err, tc.want)
		}
	}
	compressor, err := palmdoc.NewCompressor(palmdoc.Fast)
	if err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 64)
	if _, err := compressor.CompressInto(buf[1:], buf[:8]); !errors.Is(err, palmdoc.ErrOverlap) {
		t.Errorf("overlap: %v", err)
	}
	if _, err := palmdoc.DecompressInto(nil, []byte("abc")); !errors.Is(err, palmdoc.ErrOutputTooSmall) {
		t.Errorf("output bound: %v", err)
	}
	if _, err := palmdoc.NewCompressor(255); !errors.Is(err, palmdoc.ErrInvalidLevel) {
		t.Errorf("invalid compression level: %v", err)
	}
}
