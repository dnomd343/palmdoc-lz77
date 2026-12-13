#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <vector>

namespace {

constexpr palmdoc::Byte kGuard = 0xa5;

template <typename Compressor>
void CheckRoundTrip(Compressor &compressor, const palmdoc::Input input, const palmdoc::Output packed) {
    const auto buffer = packed.first(Compressor::compress_bound(input.size()));
    std::ranges::fill(buffer, 0);
    const auto size = compressor.template compress<false>(input, buffer);
    if (palmdoc::is_error(size) || size > buffer.size() || (!input.empty() && size == 0)) std::abort();
    const auto encoded = palmdoc::Input(buffer).first(size);

    const auto capacity = std::min(encoded.size() * 5, input.size() + 9);
    if (capacity < input.size()) std::abort();
    std::vector<palmdoc::Byte> decoded(capacity);
    if (palmdoc::decompress<true>(encoded, decoded) != input.size() ||
        !std::ranges::equal(palmdoc::Input(decoded).first(input.size()), input))
        std::abort();

    if (size == 0) return;
    std::vector<palmdoc::Byte> retry(size, kGuard);
    const palmdoc::Output output(retry);
    if (compressor.template compress<true>(input, output.first(size - 1)) != palmdoc::Error::OutputTooSmall ||
        retry.back() != kGuard)
        std::abort();

    // Clear partial output before verifying the retry.
    std::ranges::fill(output, 0);
    if (compressor.compress(input, output) != size || !std::ranges::equal(output, encoded)) std::abort();
}

void CheckCompression(const palmdoc::Input input) {
    static palmdoc::FastCompressor fast;
    static palmdoc::BalancedCompressor balanced;
    static palmdoc::BestCompressor best;
    std::vector<palmdoc::Byte> packed(input.size() * 2);
    CheckRoundTrip(fast, input, packed);
    CheckRoundTrip(balanced, input, packed);
    CheckRoundTrip(best, input, packed);
}

void CheckDecompression(const palmdoc::Input input) {
    const auto bound = input.size() * 5;
    std::vector<palmdoc::Byte> expected(bound);
    const auto result = palmdoc::decompress<false>(input, expected);

    std::vector<palmdoc::Byte> output(bound);
    const auto actual = palmdoc::decompress<true>(input, output);
    if (actual != result) std::abort();
    if (result == palmdoc::Error::TruncatedLiteralRun || result == palmdoc::Error::TruncatedReference ||
        result == palmdoc::Error::InvalidDistance)
        return;
    if (palmdoc::is_error(result) || result > bound) std::abort();
    const auto decoded = palmdoc::Input(expected).first(result);
    if (!std::ranges::equal(decoded, palmdoc::Input(output).first(result))) std::abort();

    std::vector<palmdoc::Byte> automatic(std::min(bound, decoded.size() + 9), kGuard);
    const palmdoc::Input bytes(automatic);
    if (palmdoc::decompress(input, automatic) != result || !std::ranges::equal(decoded, bytes.first(result)) ||
        !std::ranges::all_of(bytes.subspan(result), [](auto byte) { return byte == kGuard; }))
        std::abort();

    if (result != 0) {
        std::vector<palmdoc::Byte> short_output(result - 1);
        if (palmdoc::decompress(input, short_output) != palmdoc::Error::OutputTooSmall) std::abort();
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const palmdoc::Byte *data, const std::size_t size) {
    if (size > 65536) return 0;

    const palmdoc::Input input(data, size);
    CheckDecompression(input);
    CheckCompression(input);
    return 0;
}
