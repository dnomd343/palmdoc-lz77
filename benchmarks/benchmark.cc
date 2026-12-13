#include <benchmark/benchmark.h>
#include <fcntl.h>
#include <palmdoc/palmdoc_lz77.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using Bytes = std::vector<palmdoc::Byte>;

constexpr off_t kMaxBlockSize = 512 * 1024 * 1024;
constexpr std::size_t kDecodeExpansion = 5;

struct Block {
    Bytes raw;
    Bytes packed;
};

[[nodiscard]] bool read_file(const std::string &path, Bytes &bytes) noexcept {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;

    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > kMaxBlockSize) {
        ::close(fd);
        return false;
    }
    bytes.resize(static_cast<std::size_t>(info.st_size));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = ::read(fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        offset += static_cast<std::size_t>(count);
    }
    ::close(fd);
    return offset == bytes.size();
}

void measure(benchmark::State &state, const std::size_t raw_size, const palmdoc::Input input,
             const std::size_t capacity, const auto &codec) noexcept {
    const auto storage = std::make_unique_for_overwrite<palmdoc::Byte[]>(capacity);
    const palmdoc::Output output {storage.get(), capacity};

    // Allocate reusable codec workspace before the timed loop.
    const auto warmup = codec(input, output);
    if (palmdoc::is_error(warmup)) {
        state.SkipWithError("codec warmup failed");
        return;
    }

    benchmark::DoNotOptimize(output.data());
    for (auto _ : state) {
        auto result = codec(input, output);
        benchmark::DoNotOptimize(result);
        benchmark::ClobberMemory();
    }
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(raw_size));
    state.counters["output_bytes"] = static_cast<double>(warmup);
}

[[nodiscard]] bool prepare(Block &block) noexcept {
    const auto ctx = std::make_unique_for_overwrite<palmdoc::BestCompressor>();
    block.packed.resize(palmdoc::BestCompressor::compress_bound(block.raw.size()));
    const auto result = ctx->compress<false>(block.raw, block.packed);
    if (result > std::min(block.packed.size(), static_cast<std::size_t>(PTRDIFF_MAX) / kDecodeExpansion)) return false;
    block.packed.resize(static_cast<std::size_t>(result));

    Bytes restored(block.packed.size() * kDecodeExpansion);
    const auto decoded = palmdoc::decompress<false>(block.packed, restored);
    return decoded == block.raw.size() &&
           std::ranges::equal(block.raw, palmdoc::Input(restored).first(block.raw.size()));
}

template <typename Compressor = void>
void register_case(const std::string &name, const std::shared_ptr<const Block> &block) {
    const auto run = [block](benchmark::State &state) {
        const auto raw_size = block->raw.size();
        if constexpr (std::is_void_v<Compressor>) {
            const auto decompress = [](const palmdoc::Input input, const palmdoc::Output output) noexcept {
                return palmdoc::decompress<false>(input, output);
            };
            measure(state, raw_size, block->packed, block->packed.size() * kDecodeExpansion, decompress);
        } else {
            const auto ctx = std::make_unique_for_overwrite<Compressor>();
            const auto compress = [&ctx](const palmdoc::Input input, const palmdoc::Output output) noexcept {
                return ctx->template compress<false>(input, output);
            };
            measure(state, raw_size, block->raw, Compressor::compress_bound(raw_size), compress);
        }
    };
    benchmark::RegisterBenchmark(name, run)->UseRealTime()->Unit(benchmark::kNanosecond);
}

[[nodiscard]] int run_benchmarks(const std::span<char *const> files) {
    for (const char *arg : files) {
        const std::string path = arg;
        if (path.starts_with('-')) {
            std::cerr << "unrecognized option: " << path << '\n';
            return 1;
        }
        const auto block = std::make_shared<Block>();
        if (!read_file(path, block->raw) || !prepare(*block)) {
            std::cerr << "cannot read or validate corpus block " << path << '\n';
            return 1;
        }
        auto name = path.substr(path.find_last_of("/\\") + 1);
        if (const auto dot = name.find_last_of('.'); dot != std::string::npos && dot != 0) name.resize(dot);
        register_case<palmdoc::FastCompressor>("compress-fast/" + name, block);
        register_case<palmdoc::BalancedCompressor>("compress-balanced/" + name, block);
        register_case<palmdoc::BestCompressor>("compress-best/" + name, block);
        register_case("decompress/" + name, block);
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    benchmark::Initialize(&argc, argv); // strip recognized flags
    if (argc < 2) {
        std::cerr << "usage: palmdoc_bench FILE [FILE ...] [Google Benchmark options]\n";
        return 1;
    }
    return run_benchmarks({argv + 1, static_cast<std::size_t>(argc - 1)});
}
