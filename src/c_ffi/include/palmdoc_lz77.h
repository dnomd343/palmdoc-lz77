#ifndef PALMDOC_LZ77_H
#define PALMDOC_LZ77_H

#include <stddef.h>
#include <stdint.h>

#if defined(PALMDOC_SHARED_LIB)
#if defined(_WIN32)
#define PALMDOC_API __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define PALMDOC_API __attribute__((visibility("default")))
#endif
#endif

#ifndef PALMDOC_API
#define PALMDOC_API
#endif

#ifdef __cplusplus
#define PALMDOC_NOEXCEPT noexcept
extern "C" {
#else
#define PALMDOC_NOEXCEPT
#endif

/* Result: byte count on success (including zero), or an error code. Check before converting to size_t. */
typedef uint64_t palmdoc_result;

#define PALMDOC_ERROR_OUTPUT_TOO_SMALL (UINT64_MAX - UINT64_C(0)) /* Insufficient output capacity. */
#define PALMDOC_ERROR_INVALID_INPUT    (UINT64_MAX - UINT64_C(1)) /* Malformed compressed data. */
#define PALMDOC_ERROR_INVALID_ARGUMENT (UINT64_MAX - UINT64_C(2)) /* Invalid context, buffer or capacity. */
#define PALMDOC_ERROR_INPUT_TOO_LARGE  (UINT64_MAX - UINT64_C(3)) /* Unsupported input length. */

#define PALMDOC_ERROR_MIN (UINT64_MAX - UINT64_C(255)) /* Start of the reserved error range. */

static inline int palmdoc_is_error(palmdoc_result result) PALMDOC_NOEXCEPT {
    return result >= PALMDOC_ERROR_MIN;
}

/* Returns a static string; do not free it. Successful results return "No error". */
PALMDOC_API const char *palmdoc_error_name(palmdoc_result result) PALMDOC_NOEXCEPT;

/* Reusable compression workspace. A context must not be used concurrently. */
typedef struct palmdoc_cctx palmdoc_cctx;

/* Returns NULL on allocation failure. Later internal workspace allocation failures terminate the process. */
PALMDOC_API palmdoc_cctx *palmdoc_cctx_create(void) PALMDOC_NOEXCEPT;

/* Accepts NULL. */
PALMDOC_API void palmdoc_cctx_destroy(palmdoc_cctx *context) PALMDOC_NOEXCEPT;

/* Capacity bounds: 2 * size for compression, 5 * size for decompression.
 * Unsupported lengths return PALMDOC_ERROR_INPUT_TOO_LARGE. */
PALMDOC_API palmdoc_result palmdoc_compress_bound(size_t size) PALMDOC_NOEXCEPT;

PALMDOC_API palmdoc_result palmdoc_decompress_bound(size_t size) PALMDOC_NOEXCEPT;

/*
 * Encode/decode one record; return bytes written or an error.
 * Sizes and capacities are in bytes. Capacity must not exceed PTRDIFF_MAX.
 * Buffers must be valid and non-overlapping. NULL is allowed only with zero size/capacity.
 * Buffer pointers are not retained. On error, discard output; the context remains reusable.
 *
 * Compression requires a live context and accepts any sufficient output capacity.
 * Fast favors speed, Balanced balances speed and size, Best favors smaller output.
 */
PALMDOC_API palmdoc_result palmdoc_compress_fast(
    palmdoc_cctx *context, const void *input, size_t size, void *output, size_t capacity) PALMDOC_NOEXCEPT;

PALMDOC_API palmdoc_result palmdoc_compress_balanced(
    palmdoc_cctx *context, const void *input, size_t size, void *output, size_t capacity) PALMDOC_NOEXCEPT;

PALMDOC_API palmdoc_result palmdoc_compress_best(
    palmdoc_cctx *context, const void *input, size_t size, void *output, size_t capacity) PALMDOC_NOEXCEPT;

/* Same buffer rules; no context needed. Capacity must be at least palmdoc_decompress_bound(size),
 * even if the actual decoded output is smaller. */
PALMDOC_API palmdoc_result palmdoc_decompress(const void *input, size_t size, void *output, size_t capacity)
    PALMDOC_NOEXCEPT;

#ifdef __cplusplus
} /* extern "C" */
#endif

#undef PALMDOC_NOEXCEPT
#endif /* PALMDOC_LZ77_H */
