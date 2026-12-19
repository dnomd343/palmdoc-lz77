// This external consumer is copied into a temporary module by verify.sh.
package main

import (
	"bytes"
	"errors"
	"fmt"
	"os"
	"path/filepath"

	palmdoc "github.com/dnomd343/palmdoc-lz77/src/go_ffi/release"
)

func require(ok bool, description string) {
	if !ok {
		panic(description)
	}
}

func read(path string) []byte {
	data, err := os.ReadFile(path)
	if err != nil {
		panic(err)
	}
	return data
}

func alloc(size int, err error) []byte {
	if err != nil {
		panic(err)
	}
	return make([]byte, size)
}

func main() {
	require(len(os.Args) > 2, "pass fixture directory and .raw inputs")
	levels := []palmdoc.Level{palmdoc.Fast, palmdoc.Balanced, palmdoc.Best}
	suffix := []string{".fast", ".balanced", ".best"}
	compressors := make([]*palmdoc.Compressor, len(levels))
	for i, level := range levels {
		var err error
		compressors[i], err = palmdoc.NewCompressor(level)
		if err != nil {
			panic(err)
		}
	}
	sentinel := bytes.Repeat([]byte{0x5a}, 32)
	var checks int
	for _, path := range os.Args[2:] {
		input := read(path)
		base := filepath.Join(os.Args[1], filepath.Base(path))
		for i, compressor := range compressors {
			output := append(alloc(palmdoc.CompressBound(levels[i], len(input))), sentinel...)
			n, err := compressor.CompressInto(output[:len(output)-len(sentinel)], input)
			reference := read(base + suffix[i])
			require(err == nil && bytes.Equal(output[:n], reference), path+suffix[i]+": compression differs")
			require(bytes.Equal(output[len(output)-len(sentinel):], sentinel), "output sentinel overwritten")

			dst := append(alloc(palmdoc.DecompressBound(len(reference))), sentinel...)
			n, err = palmdoc.DecompressInto(dst[:len(dst)-len(sentinel)], reference)
			require(err == nil && bytes.Equal(dst[:n], input), path+suffix[i]+": decompression differs")
			require(bytes.Equal(dst[len(dst)-len(sentinel):], sentinel), "output sentinel overwritten")
			checks += 2
		}
	}
	for _, test := range []struct {
		data []byte
		want error
	}{
		{[]byte{3, 1}, palmdoc.ErrTruncatedLiteral},
		{[]byte{0x80}, palmdoc.ErrTruncatedRef},
		{[]byte{0x80, 0}, palmdoc.ErrInvalidDistance},
		{[]byte{0x80, 8}, palmdoc.ErrInvalidDistance},
	} {
		_, err := palmdoc.DecompressInto(alloc(palmdoc.DecompressBound(len(test.data))), test.data)
		require(errors.Is(err, test.want), fmt.Sprintf("invalid stream %x: %v", test.data, err))
	}
	buf := make([]byte, 64)
	_, err := compressors[0].CompressInto(buf[1:], buf[:8])
	require(errors.Is(err, palmdoc.ErrOverlap), "compression overlap")
	_, err = palmdoc.DecompressInto(buf, buf[1:9])
	require(errors.Is(err, palmdoc.ErrOverlap), "decompression overlap")
	_, err = compressors[0].CompressInto(nil, buf[:8])
	require(errors.Is(err, palmdoc.ErrOutputTooSmall), "compression capacity")
	_, err = palmdoc.DecompressInto(nil, buf[:8])
	require(errors.Is(err, palmdoc.ErrOutputTooSmall), "decompression capacity")
	_, err = palmdoc.NewCompressor(255)
	require(errors.Is(err, palmdoc.ErrInvalidLevel), "invalid compression level")
	fmt.Printf("Verified %d codec cases and 9 error cases\n", checks)
}
