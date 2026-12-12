#include <benchmark/benchmark.h>
#include <fcntl.h>
#include <palmdoc/palmdoc_lz77.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<palmdoc::Byte>;

template <palmdoc::Level Level>
using CompressionContext = std::conditional_t<
    Level == palmdoc::Level::Fast, palmdoc::FastCompressor,
    std::conditional_t<Level == palmdoc::Level::Balanced, palmdoc::BalancedCompressor, palmdoc::BestCompressor>>;

constexpr std::array kCompressionModes {
    std::pair {"compress-fast", palmdoc::Level::Fast},
    std::pair {"compress-balanced", palmdoc::Level::Balanced},
    std::pair {"compress-best", palmdoc::Level::Best},
};

struct Block {
    Bytes raw;
    Bytes packed;
    std::array<std::size_t, kCompressionModes.size()> compressed_sizes {};
};

bool read_file(const std::string &path, Bytes &bytes) noexcept {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;

    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        ::close(fd);
        return false;
    }
    bytes.resize(info.st_size);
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

template <bool Decode, palmdoc::Level CompressionLevel = palmdoc::Level::Best>
void measure(benchmark::State &state, const palmdoc::Input input, const std::size_t raw_size,
             const std::size_t expected_size) noexcept {
    CompressionContext<CompressionLevel> ctx;
    const auto capacity = input.size() * (Decode ? 5 : 2);
    const auto storage = std::make_unique_for_overwrite<palmdoc::Byte[]>(capacity);
    const palmdoc::Output output {storage.get(), capacity};
    const auto invoke = [&]() noexcept {
        if constexpr (Decode)
            return palmdoc::decompress<false>(input, output);
        else
            return ctx.template compress<false>(input, output);
    };

    // Allocate reusable codec workspace before the timed loop.
    const auto warmup = invoke();
    if (palmdoc::is_error(warmup) || warmup != expected_size) {
        state.SkipWithError("codec warmup failed");
        return;
    }

    // The same input and capacity were validated above; expose the output before timing.
    benchmark::DoNotOptimize(output.data());
    for (auto _ : state) {
        auto result = invoke();
        benchmark::DoNotOptimize(result);
        benchmark::ClobberMemory();
    }
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(raw_size));
    state.counters["output_bytes"] = static_cast<double>(warmup);
}

template <palmdoc::Level CompressionLevel>
bool prepare_level(Block &block, const std::size_t index) noexcept {
    Bytes packed(block.raw.size() * 2);
    Bytes restored;
    CompressionContext<CompressionLevel> ctx;
    const auto result = ctx.compress(block.raw, packed);
    if (palmdoc::is_error(result) || result > packed.size()) return false;

    const auto stream = palmdoc::Input(packed).first(result);
    restored.resize(result * 5);
    const auto decoded = palmdoc::decompress(stream, restored);
    if (palmdoc::is_error(decoded) || decoded != block.raw.size()) return false;
    if (!std::equal(block.raw.begin(), block.raw.end(), restored.begin())) return false;

    block.compressed_sizes[index] = result;
    if constexpr (CompressionLevel == palmdoc::Level::Best) {
        block.packed.assign(stream.begin(), stream.end());
    }
    return true;
}

bool prepare(Block &block) noexcept {
    return prepare_level<palmdoc::Level::Fast>(block, 0) && prepare_level<palmdoc::Level::Balanced>(block, 1) &&
           prepare_level<palmdoc::Level::Best>(block, 2);
}

void register_block(const std::string &name, const std::shared_ptr<Block> &block) noexcept {
    const auto raw_size = block->raw.size();
    for (std::size_t index = 0; index < kCompressionModes.size(); ++index) {
        const auto [operation, level] = kCompressionModes[index];
        const auto expected_size = block->compressed_sizes[index];
        const auto compress = [block, raw_size, level, expected_size](benchmark::State &state) noexcept {
            if (level == palmdoc::Level::Fast)
                measure<false, palmdoc::Level::Fast>(state, block->raw, raw_size, expected_size);
            else if (level == palmdoc::Level::Balanced)
                measure<false, palmdoc::Level::Balanced>(state, block->raw, raw_size, expected_size);
            else
                measure<false, palmdoc::Level::Best>(state, block->raw, raw_size, expected_size);
        };
        benchmark::RegisterBenchmark(std::string(operation) + "/" + name, compress)
            ->UseRealTime()
            ->Unit(benchmark::kNanosecond);
    }

    const auto decompress = [block, raw_size](benchmark::State &state) noexcept {
        measure<true>(state, block->packed, raw_size, raw_size);
    };
    benchmark::RegisterBenchmark("decompress/" + name, decompress)->UseRealTime()->Unit(benchmark::kNanosecond);
}

} // namespace

int run_benchmarks(int argc, char **const argv) noexcept {
    // Google Benchmark removes recognized flags; remaining arguments are input files.
    benchmark::Initialize(&argc, argv);
    if (argc < 2) {
        std::cerr << "usage: palmdoc_bench FILE [FILE ...] [Google Benchmark options]\n";
        return 1;
    }

    for (int index = 1; index < argc; ++index) {
        const std::string path = argv[index];
        if (path.starts_with('-')) {
            std::cerr << "unrecognized option: " << path << '\n';
            return 1;
        }
        auto name = path.substr(path.find_last_of("/\\") + 1);
        if (const auto dot = name.find_last_of('.'); dot != std::string::npos && dot != 0) name.resize(dot);
        const auto block = std::make_shared<Block>();
        if (!read_file(path, block->raw) || !prepare(*block)) {
            std::cerr << "cannot read or validate corpus block " << path << '\n';
            return 1;
        }
        register_block(name, block);
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

int main(const int argc, char **const argv) noexcept {
    if (argc >= 2) return run_benchmarks(argc, argv);
    std::cerr << "usage: palmdoc_bench FILE [FILE ...] [Google Benchmark options]\n";
    return 1;
}
