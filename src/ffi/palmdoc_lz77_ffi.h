#ifndef PDLZ77_FFI_H
#define PDLZ77_FFI_H

#include <stddef.h>
#include <stdint.h>

#ifndef PDLZ77_EXPORT
#define PDLZ77_EXPORT
#endif

#ifdef __cplusplus
#define PDLZ77_NOEXCEPT noexcept
extern "C" {
#else
#define PDLZ77_NOEXCEPT
#endif

/* Results below PDLZ77_ERROR_MIN are byte counts. */
typedef uint64_t pdlz77_result;

#define PDLZ77_ALLOCATION_FAILED     (UINT64_MAX - UINT64_C(0x00))
#define PDLZ77_INPUT_TOO_LARGE       (UINT64_MAX - UINT64_C(0x01))
#define PDLZ77_OUTPUT_TOO_SMALL      (UINT64_MAX - UINT64_C(0x02))
#define PDLZ77_TRUNCATED_LITERAL_RUN (UINT64_MAX - UINT64_C(0x10))
#define PDLZ77_TRUNCATED_REFERENCE   (UINT64_MAX - UINT64_C(0x11))
#define PDLZ77_INVALID_DISTANCE      (UINT64_MAX - UINT64_C(0x12))
#define PDLZ77_ERROR_MIN             (UINT64_MAX - UINT64_C(0xff))

/* Context creation returns NULL on allocation failure. */

typedef struct pdlz77_fast_ctx pdlz77_fast_ctx;
PDLZ77_EXPORT pdlz77_fast_ctx *pdlz77_fast_ctx_create(void) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT void pdlz77_fast_ctx_destroy(const pdlz77_fast_ctx *ctx) PDLZ77_NOEXCEPT;

typedef struct pdlz77_balanced_ctx pdlz77_balanced_ctx;
PDLZ77_EXPORT pdlz77_balanced_ctx *pdlz77_balanced_ctx_create(void) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT void pdlz77_balanced_ctx_destroy(const pdlz77_balanced_ctx *ctx) PDLZ77_NOEXCEPT;

typedef struct pdlz77_best_ctx pdlz77_best_ctx;
PDLZ77_EXPORT pdlz77_best_ctx *pdlz77_best_ctx_create(void) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT void pdlz77_best_ctx_destroy(const pdlz77_best_ctx *ctx) PDLZ77_NOEXCEPT;

/*
 * Input and output buffers must be disjoint, and output may be partially written on error.
 * Compress with exclusive use of a live context and output capacity within `PTRDIFF_MAX`.
 */

/*
 * Fast accepts up to `min(UINT32_MAX, floor(2 * PTRDIFF_MAX / 3))` input bytes.
 * The unsafe entry requires at least `size + ceil(size / 2)` writable output bytes.
 */
PDLZ77_EXPORT pdlz77_result pdlz77_compress_fast(
    pdlz77_fast_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT pdlz77_result pdlz77_compress_fast_unsafe(
    pdlz77_fast_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) PDLZ77_NOEXCEPT;

/*
 * Balanced accepts up to `min(UINT32_MAX, floor(2 * PTRDIFF_MAX / 3))` input bytes.
 * The unsafe entry requires at least `size + ceil(size / 2)` writable output bytes.
 */
PDLZ77_EXPORT pdlz77_result pdlz77_compress_balanced(
    pdlz77_balanced_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT pdlz77_result pdlz77_compress_balanced_unsafe(
    pdlz77_balanced_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) PDLZ77_NOEXCEPT;

/*
 * Best accepts up to `min(UINT32_MAX / 4 - 8, floor(8 * PTRDIFF_MAX / 9))` input bytes.
 * The unsafe entry requires at least `size + ceil(size / 8)` writable output bytes.
 * Both return PDLZ77_ALLOCATION_FAILED if workspace growth fails.
 */
PDLZ77_EXPORT pdlz77_result pdlz77_compress_best(
    pdlz77_best_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT pdlz77_result pdlz77_compress_best_unsafe(
    pdlz77_best_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) PDLZ77_NOEXCEPT;

/*
 * The checked entry caps input at `PTRDIFF_MAX / 5` bytes and may need up to 9 bytes past the decoded size.
 * The unsafe entry requires at least `5 * size` writable output bytes, a bound that must fit in `size_t`.
 */
PDLZ77_EXPORT pdlz77_result pdlz77_decompress(
    const uint8_t *input, size_t size, uint8_t *output, size_t capacity) PDLZ77_NOEXCEPT;
PDLZ77_EXPORT pdlz77_result pdlz77_decompress_unsafe(
    const uint8_t *input, size_t size, uint8_t *output) PDLZ77_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef PDLZ77_NOEXCEPT
#endif /* PDLZ77_FFI_H */
