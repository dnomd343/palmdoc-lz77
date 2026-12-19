//go:build 386 || arm.7 || amd64 || arm64 || loong64 || ppc64le || riscv64 || s390x

// Package palmdoc implements the PalmDOC codec using generated Go assembly.
package palmdoc

import (
	"errors"
	"math"
	"unsafe"
)

// Level selects a compression preset.
type Level uint8

const (
	Fast Level = iota
	Balanced
	Best
)

var (
	ErrInvalidLevel     = errors.New("palmdoc: invalid compression level")
	ErrInputTooLarge    = errors.New("palmdoc: input too large")
	ErrOutputTooSmall   = errors.New("palmdoc: output buffer too small")
	ErrOverlap          = errors.New("palmdoc: input and output overlap")
	ErrTruncatedLiteral = errors.New("palmdoc: truncated literal run")
	ErrTruncatedRef     = errors.New("palmdoc: truncated reference")
	ErrInvalidDistance  = errors.New("palmdoc: invalid reference distance")
	errUnexpectedResult = errors.New("palmdoc: unexpected kernel result")
)

// CompressBound returns the required output buffer size for n input bytes.
func CompressBound(level Level, n int) (int, error) {
	if n < 0 {
		return 0, ErrInputTooLarge
	}
	switch level {
	case Fast, Balanced:
		const limit = min(math.MaxInt/3*2+math.MaxInt%3/2, math.MaxUint32)
		if n > limit {
			return 0, ErrInputTooLarge
		}
		return n + (n+1)/2, nil
	case Best:
		if n > math.MaxUint32/4-8 {
			return 0, ErrInputTooLarge
		}
		return n + (n+7)/8, nil
	default:
		return 0, ErrInvalidLevel
	}
}

// DecompressBound returns the required output buffer size for n compressed bytes.
func DecompressBound(n int) (int, error) {
	if n < 0 || n > math.MaxInt/5 {
		return 0, ErrInputTooLarge
	}
	return n * 5, nil
}

// Compressor owns a reusable workspace. Do not copy it or use it concurrently.
// Its zero value returns ErrInvalidLevel.
type Compressor struct {
	level     Level
	workspace []uint32
	scratch   []uint16
}

// NewCompressor allocates the workspace for level.
func NewCompressor(level Level) (*Compressor, error) {
	var words int
	switch level {
	case Fast:
		words = 24 * 1024 / 4
	case Balanced:
		words = 40 * 1024 / 4
	case Best:
		words = 88 * 1024 / 4
	default:
		return nil, ErrInvalidLevel
	}
	return &Compressor{level: level, workspace: make([]uint32, words)}, nil
}

// CompressInto compresses src into a disjoint dst of at least CompressBound bytes.
func (c *Compressor) CompressInto(dst, src []byte) (int, error) {
	if len(c.workspace) == 0 {
		return 0, ErrInvalidLevel
	}
	bound, err := CompressBound(c.level, len(src))
	if err != nil {
		return 0, err
	}
	if len(src) == 0 {
		return 0, nil
	}
	if err := validate(dst, src, bound); err != nil {
		return 0, err
	}
	work := unsafe.Pointer(unsafe.SliceData(c.workspace))
	in := unsafe.Pointer(unsafe.SliceData(src))
	out := unsafe.Pointer(unsafe.SliceData(dst))
	n := len(src)
	var result int
	switch c.level {
	case Fast:
		result = pdlz77_compress_fast_unsafe(work, in, n, out)
	case Balanced:
		result = pdlz77_compress_balanced_unsafe(work, in, n, out)
	case Best:
		if cap(c.scratch) < n {
			c.scratch = make([]uint16, n)
		}
		result = pdlz77_compress_best_unsafe(work, in, n, out, unsafe.Pointer(unsafe.SliceData(c.scratch)))
	}
	return outputSize(result, bound)
}

// DecompressInto decodes src into a disjoint dst of at least DecompressBound bytes.
func DecompressInto(dst, src []byte) (int, error) {
	if len(src) == 0 {
		return 0, nil
	}
	bound, err := DecompressBound(len(src))
	if err != nil {
		return 0, err
	}
	if err := validate(dst, src, bound); err != nil {
		return 0, err
	}
	result := pdlz77_decompress_unsafe(unsafe.Pointer(unsafe.SliceData(src)), len(src), unsafe.Pointer(unsafe.SliceData(dst)))
	switch result {
	case -17:
		return 0, ErrTruncatedLiteral
	case -18:
		return 0, ErrTruncatedRef
	case -19:
		return 0, ErrInvalidDistance
	}
	return outputSize(result, bound)
}

func validate(dst, src []byte, bound int) error {
	if len(dst) < bound {
		return ErrOutputTooSmall
	}
	in := uintptr(unsafe.Pointer(unsafe.SliceData(src)))
	out := uintptr(unsafe.Pointer(unsafe.SliceData(dst)))
	if (in <= out && out-in < uintptr(len(src))) || (out < in && in-out < uintptr(bound)) {
		return ErrOverlap
	}
	return nil
}

func outputSize(result int, bound int) (int, error) {
	if result < 0 || result > bound {
		return 0, errUnexpectedResult
	}
	return result, nil
}

//go:noescape
func pdlz77_compress_fast_unsafe(workspace, src unsafe.Pointer, size int, dst unsafe.Pointer) (result int)

//go:noescape
func pdlz77_compress_balanced_unsafe(workspace, src unsafe.Pointer, size int, dst unsafe.Pointer) (result int)

//go:noescape
func pdlz77_compress_best_unsafe(workspace, src unsafe.Pointer, size int, dst, scratch unsafe.Pointer) (result int)

//go:noescape
func pdlz77_decompress_unsafe(src unsafe.Pointer, size int, dst unsafe.Pointer) (result int)
