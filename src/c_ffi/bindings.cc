#include <palmdoc/palmdoc_lz77.h>
#include <palmdoc_lz77.h>

#include <new>

struct palmdoc_cctx {
    palmdoc::Compressor value;
};

static_assert(PALMDOC_ERROR_OUTPUT_TOO_SMALL == palmdoc::Error::OutputTooSmall);
static_assert(PALMDOC_ERROR_INVALID_INPUT == palmdoc::Error::InvalidInput);
static_assert(PALMDOC_ERROR_MIN == palmdoc::kErrorMin);

namespace {

constexpr std::size_t kMaxCompressInput = (UINT32_MAX / 2 - 16) / 2;

bool valid_buffers(const void *input, std::size_t size, void *output, std::size_t capacity) noexcept {
    return (input || size == 0) && (output || capacity == 0) && capacity <= PTRDIFF_MAX && capacity < PALMDOC_ERROR_MIN;
}

palmdoc_result bound(std::size_t size, std::size_t factor) noexcept {
    if (size > static_cast<std::size_t>(PTRDIFF_MAX) / factor || size > (PALMDOC_ERROR_MIN - 1) / factor)
        return PALMDOC_ERROR_INPUT_TOO_LARGE;
    return size * factor;
}

inline palmdoc_result compress(palmdoc_cctx *context, const void *input, std::size_t size, void *output,
                               std::size_t capacity, palmdoc::Level level) noexcept {
    if (!context || !valid_buffers(input, size, output, capacity)) return PALMDOC_ERROR_INVALID_ARGUMENT;
    const auto required = palmdoc_compress_bound(size);
    if (palmdoc_is_error(required)) return required;
    if (size == 0) return 0;
    if (capacity == 0) return PALMDOC_ERROR_OUTPUT_TOO_SMALL;
    return context->value.compress({static_cast<const unsigned char *>(input), size},
                                   {static_cast<unsigned char *>(output), capacity}, level, palmdoc::Index::Chain);
}

} // namespace

extern "C" {

const char *palmdoc_error_name(palmdoc_result result) noexcept {
    if (!palmdoc_is_error(result)) return "No error";
    switch (result) {
        case PALMDOC_ERROR_OUTPUT_TOO_SMALL:
            return "Output buffer too small";
        case PALMDOC_ERROR_INVALID_INPUT:
            return "Malformed PalmDOC data";
        case PALMDOC_ERROR_INVALID_ARGUMENT:
            return "Invalid argument";
        case PALMDOC_ERROR_INPUT_TOO_LARGE:
            return "Input too large";
        default:
            return "Unknown error";
    }
}

palmdoc_result palmdoc_compress_bound(std::size_t size) noexcept {
    if (size > kMaxCompressInput) return PALMDOC_ERROR_INPUT_TOO_LARGE;
    return bound(size, 2);
}

palmdoc_result palmdoc_decompress_bound(std::size_t size) noexcept {
    return bound(size, 5);
}

palmdoc_cctx *palmdoc_cctx_create() noexcept {
    return new (std::nothrow) palmdoc_cctx;
}

void palmdoc_cctx_destroy(palmdoc_cctx *context) noexcept {
    delete context;
}

palmdoc_result palmdoc_compress_fast(palmdoc_cctx *context, const void *input, std::size_t size, void *output,
                                     std::size_t capacity) noexcept {
    return compress(context, input, size, output, capacity, palmdoc::Level::Fast);
}

palmdoc_result palmdoc_compress_balanced(palmdoc_cctx *context, const void *input, std::size_t size, void *output,
                                         std::size_t capacity) noexcept {
    return compress(context, input, size, output, capacity, palmdoc::Level::Balanced);
}

palmdoc_result palmdoc_compress_best(palmdoc_cctx *context, const void *input, std::size_t size, void *output,
                                     std::size_t capacity) noexcept {
    return compress(context, input, size, output, capacity, palmdoc::Level::Best);
}

palmdoc_result palmdoc_decompress(const void *input, std::size_t size, void *output, std::size_t capacity) noexcept {
    if (!valid_buffers(input, size, output, capacity)) return PALMDOC_ERROR_INVALID_ARGUMENT;
    const auto required = palmdoc_decompress_bound(size);
    if (palmdoc_is_error(required)) return required;
    if (capacity < required) return PALMDOC_ERROR_OUTPUT_TOO_SMALL;
    if (size == 0) return 0;
    return palmdoc::decompress({static_cast<const unsigned char *>(input), size},
                               {static_cast<unsigned char *>(output), capacity});
}

} // extern "C"
