#include "palmdoc_lz77.h"

using namespace palmdoc;

// The Go ABI0 entry points use a native-width int for sizes and results.
static_assert(sizeof(long) == sizeof(void *));
static_assert(sizeof(std::size_t) == sizeof(long));

static_assert(sizeof(FastCompressor) == 24 * 1024 && alignof(FastCompressor) == 4);
static_assert(sizeof(BalancedCompressor) == 40 * 1024 && alignof(BalancedCompressor) == 4);
static_assert(sizeof(BestCompressor) == 88 * 1024 && alignof(BestCompressor) == 4);

// Go's buffer bounds keep byte counts within LONG_MAX. Errors use small
// negative values, encoded in the low bits of the unsigned Result.
static constexpr long pdlz77_result(Result result) {
    return static_cast<long>(std::bit_cast<std::int64_t>(result));
}
static_assert(pdlz77_result(Error::TruncatedLiteralRun) == -17);
static_assert(pdlz77_result(Error::TruncatedReference) == -18);
static_assert(pdlz77_result(Error::InvalidDistance) == -19);

extern "C" long pdlz77_compress_fast_unsafe(void *workspace, const void *src, long size, void *dst) {
    auto *codec = new (workspace) FastCompressor;
    return pdlz77_result(codec->compress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}));
}
extern "C" long pdlz77_compress_balanced_unsafe(void *workspace, const void *src, long size, void *dst) {
    auto *codec = new (workspace) BalancedCompressor;
    return pdlz77_result(codec->compress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}));
}
extern "C" long pdlz77_compress_best_unsafe(void *workspace, const void *src, long size, void *dst, void *scratch) {
    if (size == 0) return 0;
    auto *codec = new (workspace) BestCompressor;
    return pdlz77_result(codec->compress_external({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}, scratch));
}
extern "C" long pdlz77_decompress_unsafe(const void *src, long size, void *dst) {
    return pdlz77_result(palmdoc::decompress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), static_cast<size_t>(size) * 5}));
}

// Resolve ordinary library calls to inline functions in this translation unit.
// The compiler runs with -fno-builtin, so these calls can see the bodies.
// PalmDOC literals and back-references use the fixed-size cases below.
#if defined(__GLIBC__)
#define PDLZ77_LIBC_NOEXCEPT noexcept
#else
#define PDLZ77_LIBC_NOEXCEPT
#endif

extern "C" {
__attribute__((visibility("hidden"), always_inline, no_builtin))
inline void *memcpy(void *dst, const void *src, std::size_t size) PDLZ77_LIBC_NOEXCEPT {
    auto *out = static_cast<unsigned char *>(dst);
    const auto *in = static_cast<const unsigned char *>(src);
    switch (size) {
    case 0: return dst;
    case 1: __builtin_memcpy_inline(dst, src, 1); return dst;
    case 2: __builtin_memcpy_inline(dst, src, 2); return dst;
    case 3: __builtin_memcpy_inline(dst, src, 3); return dst;
    case 4: __builtin_memcpy_inline(dst, src, 4); return dst;
    case 5: __builtin_memcpy_inline(dst, src, 5); return dst;
    case 6: __builtin_memcpy_inline(dst, src, 6); return dst;
    case 7: __builtin_memcpy_inline(dst, src, 7); return dst;
    case 8: __builtin_memcpy_inline(dst, src, 8); return dst;
    case 9: __builtin_memcpy_inline(dst, src, 9); return dst;
    case 10: __builtin_memcpy_inline(dst, src, 10); return dst;
    }
    for (std::size_t i = 0; i < size; ++i) out[i] = in[i];
    return dst;
}

__attribute__((visibility("hidden"), always_inline, no_builtin))
inline void *memset(void *dst, int value, std::size_t size) PDLZ77_LIBC_NOEXCEPT {
    auto *out = static_cast<unsigned char *>(dst);
    switch (size) {
    case 0: return dst;
    case 1: __builtin_memset_inline(dst, value, 1); return dst;
    case 2: __builtin_memset_inline(dst, value, 2); return dst;
    case 3: __builtin_memset_inline(dst, value, 3); return dst;
    case 4: __builtin_memset_inline(dst, value, 4); return dst;
    case 5: __builtin_memset_inline(dst, value, 5); return dst;
    case 6: __builtin_memset_inline(dst, value, 6); return dst;
    case 7: __builtin_memset_inline(dst, value, 7); return dst;
    case 8: __builtin_memset_inline(dst, value, 8); return dst;
    case 9: __builtin_memset_inline(dst, value, 9); return dst;
    case 10: __builtin_memset_inline(dst, value, 10); return dst;
    }
    for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<unsigned char>(value);
    return dst;
}

__attribute__((visibility("hidden"), always_inline, no_builtin))
inline int memcmp(const void *lhs, const void *rhs, std::size_t size) PDLZ77_LIBC_NOEXCEPT {
    const auto *a = static_cast<const unsigned char *>(lhs);
    const auto *b = static_cast<const unsigned char *>(rhs);
    for (std::size_t i = 0; i < size; ++i)
        if (a[i] != b[i]) return int(a[i]) - int(b[i]);
    return 0;
}
}
