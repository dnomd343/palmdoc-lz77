#include "palmdoc_lz77.h"

using namespace palmdoc;
static_assert(sizeof(FastCompressor) == 24 * 1024 && alignof(FastCompressor) == 4);
static_assert(sizeof(BalancedCompressor) == 40 * 1024 && alignof(BalancedCompressor) == 4);
static_assert(sizeof(BestCompressor) == 88 * 1024 && alignof(BestCompressor) == 4);

extern "C" long pdlz77_compress_fast_unsafe(void *workspace, const void *src, long size, void *dst) {
    auto *codec = new (workspace) FastCompressor;
    return std::bit_cast<long>(codec->compress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}));
}
extern "C" long pdlz77_compress_balanced_unsafe(void *workspace, const void *src, long size, void *dst) {
    auto *codec = new (workspace) BalancedCompressor;
    return std::bit_cast<long>(codec->compress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}));
}
extern "C" long pdlz77_compress_best_unsafe(void *workspace, const void *src, long size, void *dst, void *scratch) {
    if (size == 0) return 0;
    auto *codec = new (workspace) BestCompressor;
    return std::bit_cast<long>(codec->compress_external({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), codec->compress_bound(size)}, scratch));
}
extern "C" long pdlz77_decompress_unsafe(const void *src, long size, void *dst) {
    return std::bit_cast<long>(palmdoc::decompress<false>({static_cast<const Byte *>(src), static_cast<size_t>(size)},
        {static_cast<Byte *>(dst), static_cast<size_t>(size) * 5}));
}
