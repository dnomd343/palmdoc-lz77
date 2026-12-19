//go:build 386 || arm.7 || amd64 || arm64 || loong64 || ppc64le || riscv64 || s390x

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
			src := make([]byte, len(input)+1)[1:]
			copy(src, input)
			packed := make([]byte, bound+1)[1:]
			n, err := compressor.CompressInto(packed, src)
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
			output := make([]byte, bound+1)[1:]
			size, err := palmdoc.DecompressInto(output, packed[:n])
			if err != nil || !bytes.Equal(output[:size], input) {
				t.Fatalf("level %d input %d: round trip got %d bytes, %v", level, i, size, err)
			}
		}
	}
}

func TestFastMatchChainAtRecordEnd(t *testing.T) {
	compressor, err := palmdoc.NewCompressor(palmdoc.Fast)
	if err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		suffix string
		token  byte
	}{
		{"ABCDEFG", 0x94},
		{"ABCDEFGH", 0x95},
	} {
		t.Run(tc.suffix, func(t *testing.T) {
			// The newer ABC match ends at '~'. The older match reaches EOF.
			src := []byte("ABCDEFGHJKLM|ABC~!" + tc.suffix)
			want := append([]byte("ABCDEFGHJKLM|\x80\x68~!\x80"), tc.token)
			var dst [64]byte
			n, err := compressor.CompressInto(dst[:], src)
			if err != nil || n != len(want) || !bytes.Equal(dst[:n], want) {
				t.Fatalf("CompressInto returned %d, %v, want %x", n, err, want)
			}
		})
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

func TestBoundsAtMaximumInput(t *testing.T) {
	maxInt := int(^uint(0) >> 1)
	fastMax := min(uint64(maxInt)/3*2+uint64(maxInt)%3/2, 1<<32-1)
	for _, tc := range []struct {
		level palmdoc.Level
		max   int
		extra int
	}{
		{palmdoc.Fast, int(fastMax), int((fastMax + 1) / 2)},
		{palmdoc.Balanced, int(fastMax), int((fastMax + 1) / 2)},
		{palmdoc.Best, (1<<32-1)/4 - 8, ((1<<32-1)/4 - 8 + 7) / 8},
	} {
		bound, err := palmdoc.CompressBound(tc.level, tc.max)
		if err != nil || bound != tc.max+tc.extra {
			t.Errorf("level %d maximum input: got %d, %v", tc.level, bound, err)
		}
		if _, err := palmdoc.CompressBound(tc.level, tc.max+1); !errors.Is(err, palmdoc.ErrInputTooLarge) {
			t.Errorf("level %d above maximum: got %v", tc.level, err)
		}
	}
	maxCompressed := maxInt / 5
	bound, err := palmdoc.DecompressBound(maxCompressed)
	if err != nil || bound != maxCompressed*5 {
		t.Errorf("maximum compressed input: got %d, %v", bound, err)
	}
	if _, err := palmdoc.DecompressBound(maxCompressed + 1); !errors.Is(err, palmdoc.ErrInputTooLarge) {
		t.Errorf("above maximum compressed input: got %v", err)
	}
}
