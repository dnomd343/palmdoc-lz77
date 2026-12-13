#pragma once

#include <palmdoc/palmdoc_lz77.h>

#include <new>

#include "palmdoc_lz77_ffi.h"

static_assert(PDLZ77_ALLOCATION_FAILED == palmdoc::Error::AllocationFailed);
static_assert(PDLZ77_INPUT_TOO_LARGE == palmdoc::Error::InputTooLarge);
static_assert(PDLZ77_OUTPUT_TOO_SMALL == palmdoc::Error::OutputTooSmall);
static_assert(PDLZ77_TRUNCATED_LITERAL_RUN == palmdoc::Error::TruncatedLiteralRun);
static_assert(PDLZ77_TRUNCATED_REFERENCE == palmdoc::Error::TruncatedReference);
static_assert(PDLZ77_INVALID_DISTANCE == palmdoc::Error::InvalidDistance);
static_assert(palmdoc::is_error(PDLZ77_ERROR_MIN));
static_assert(!palmdoc::is_error(PDLZ77_ERROR_MIN - 1));

struct pdlz77_fast_ctx {
    palmdoc::FastCompressor compressor;
};

struct pdlz77_balanced_ctx {
    palmdoc::BalancedCompressor compressor;
};

struct pdlz77_best_ctx {
    palmdoc::BestCompressor compressor;
};

pdlz77_fast_ctx *pdlz77_fast_ctx_create() noexcept {
    return new (std::nothrow) pdlz77_fast_ctx;
}

pdlz77_balanced_ctx *pdlz77_balanced_ctx_create() noexcept {
    return new (std::nothrow) pdlz77_balanced_ctx;
}

pdlz77_best_ctx *pdlz77_best_ctx_create() noexcept {
    return new (std::nothrow) pdlz77_best_ctx;
}

void pdlz77_fast_ctx_destroy(const pdlz77_fast_ctx *ctx) noexcept {
    delete ctx;
}

void pdlz77_balanced_ctx_destroy(const pdlz77_balanced_ctx *ctx) noexcept {
    delete ctx;
}

void pdlz77_best_ctx_destroy(const pdlz77_best_ctx *ctx) noexcept {
    delete ctx;
}

pdlz77_result pdlz77_compress_fast(
    pdlz77_fast_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) noexcept {
    return ctx->compressor.compress<true>({input, size}, {output, capacity});
}

pdlz77_result pdlz77_compress_fast_unsafe(
    pdlz77_fast_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) noexcept {
    return ctx->compressor.compress<false>({input, size}, {output, 0});
}

pdlz77_result pdlz77_compress_balanced(
    pdlz77_balanced_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) noexcept {
    return ctx->compressor.compress<true>({input, size}, {output, capacity});
}

pdlz77_result pdlz77_compress_balanced_unsafe(
    pdlz77_balanced_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) noexcept {
    return ctx->compressor.compress<false>({input, size}, {output, 0});
}

pdlz77_result pdlz77_compress_best(
    pdlz77_best_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output, size_t capacity) noexcept {
    return ctx->compressor.compress<true>({input, size}, {output, capacity});
}

pdlz77_result pdlz77_compress_best_unsafe(
    pdlz77_best_ctx *ctx, const uint8_t *input, size_t size, uint8_t *output) noexcept {
    return ctx->compressor.compress<false>({input, size}, {output, 0});
}

pdlz77_result pdlz77_decompress(const uint8_t *input, size_t size, uint8_t *output, size_t capacity) noexcept {
    return palmdoc::decompress<true>({input, size}, {output, capacity});
}

pdlz77_result pdlz77_decompress_unsafe(const uint8_t *input, size_t size, uint8_t *output) noexcept {
    return palmdoc::decompress<false>({input, size}, {output, 0});
}
