#include <benchmark/benchmark.h>
#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<palmdoc::Byte>;

constexpr std::array kCompressionModes {
    std::pair {"compress-fast", palmdoc::Level::Fast},
    std::pair {"compress-balanced", palmdoc::Level::Balanced},
    std::pair {"compress-best", palmdoc::Level::Best},
};

constexpr std::size_t output_capacity(const std::size_t input_size, const bool decode) noexcept {
    return (decode ? 5 : 2) * input_size;
}

struct Block {
    Bytes raw;
    Bytes packed;
    std::array<std::size_t, kCompressionModes.size()> compressed_sizes {};
};

bool read(const std::filesystem::path &path, Bytes &bytes) noexcept {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return false;
    const auto size = input.tellg();
    if (size <= 0) return false;
    bytes.resize(size);
    input.seekg(0);
    return static_cast<bool>(input.read(reinterpret_cast<char *>(bytes.data()), size));
}

struct Compressor {
    std::unique_ptr<palmdoc::FastCompressor> fast;
    std::unique_ptr<palmdoc::BalancedCompressor> balanced;
    std::unique_ptr<palmdoc::BestCompressor> best;

    palmdoc::Result compress(palmdoc::Input input, palmdoc::Output output, palmdoc::Level level) noexcept {
        const auto run = [&]<typename T>(std::unique_ptr<T> &ctx) {
            if (!ctx) ctx = std::make_unique<T>();
            return ctx->compress(input, output);
        };
        if (level == palmdoc::Level::Fast) return run(fast);
        if (level == palmdoc::Level::Balanced) return run(balanced);
        return run(best);
    }
};

template <bool Decode>
void measure(benchmark::State &state, const palmdoc::Input input, const std::size_t raw_size,
             const palmdoc::Level level, const std::size_t expected_size) noexcept {
    Compressor ctx;
    const auto capacity = output_capacity(input.size(), Decode);
    const auto storage = std::make_unique_for_overwrite<palmdoc::Byte[]>(capacity);
    const palmdoc::Output output {storage.get(), capacity};
    const auto invoke = [&]() noexcept {
        if constexpr (Decode)
            return palmdoc::decompress(input, output);
        else
            return ctx.compress(input, output, level);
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

bool prepare(Block &block) {
    Bytes packed(output_capacity(block.raw.size(), false));
    Bytes repeated(packed.size());
    Bytes restored;

    for (std::size_t index = 0; index < kCompressionModes.size(); ++index) {
        const auto level = kCompressionModes[index].second;
        Compressor first, second;
        const auto result = first.compress(block.raw, packed, level);
        const auto repeat = second.compress(block.raw, repeated, level);
        if (palmdoc::is_error(result) || palmdoc::is_error(repeat) || result != repeat) return false;

        const auto stream = palmdoc::Input{packed}.first(result);
        if (!std::ranges::equal(stream, palmdoc::Input{repeated}.first(result))) return false;

        restored.resize(output_capacity(result, true));
        const auto decoded = palmdoc::decompress(stream, restored);
        if (palmdoc::is_error(decoded) || decoded != block.raw.size()) return false;
        if (!std::equal(block.raw.begin(), block.raw.end(), restored.begin())) return false;

        block.compressed_sizes[index] = result;
        if (level == palmdoc::Level::Best) {
            block.packed.assign(stream.begin(), stream.end());
        }
    }
    return true;
}

void register_block(const std::string &name, const std::shared_ptr<Block> &block) {
    const auto raw_size = block->raw.size();
    for (std::size_t index = 0; index < kCompressionModes.size(); ++index) {
        const auto [operation, level] = kCompressionModes[index];
        const auto expected_size = block->compressed_sizes[index];
        const auto compress = [block, raw_size, level, expected_size](benchmark::State &state) noexcept {
            measure<false>(state, block->raw, raw_size, level, expected_size);
        };
        benchmark::RegisterBenchmark(std::string(operation) + "/" + name, compress)
            ->UseRealTime()
            ->Unit(benchmark::kNanosecond);
    }

    const auto decompress = [block, raw_size](benchmark::State &state) noexcept {
        measure<true>(state, block->packed, raw_size, palmdoc::Level::Best, raw_size);
    };
    benchmark::RegisterBenchmark("decompress/" + name, decompress)->UseRealTime()->Unit(benchmark::kNanosecond);
}

int run_benchmarks(int argc, char **argv) noexcept {
    const std::filesystem::path corpus = argv[1];
    // Forward Google Benchmark's options with the original program name.
    argv[1] = argv[0];
    argc -= 1;
    argv += 1;
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;

    std::vector<std::filesystem::path> paths;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(corpus, error);
         !error && it != std::filesystem::recursive_directory_iterator{}; it.increment(error)) {
        const bool regular = it->is_regular_file(error);
        if (error) break;
        if (regular && it->path().extension() == ".raw") paths.push_back(it->path());
    }
    if (error) {
        std::cerr << "cannot list corpus: " << error.message() << '\n';
        return 1;
    }
    std::ranges::sort(paths);
    if (paths.empty()) {
        std::cerr << "corpus has no .raw files\n";
        return 1;
    }

    std::set<std::string> names;
    for (const auto &path : paths) {
        const auto name = path.stem().string();
        if (!names.insert(name).second) {
            std::cerr << "duplicate corpus block name " << name << '\n';
            return 1;
        }
        const auto block = std::make_shared<Block>();
        if (!read(path, block->raw) || !prepare(*block)) {
            std::cerr << "cannot read or validate corpus block " << path << '\n';
            return 1;
        }
        register_block(name, block);
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

} // namespace

int main(const int argc, char **argv) noexcept {
    if (argc >= 2) return run_benchmarks(argc, argv);
    std::cerr << "usage: palmdoc_bench CORPUS_DIR [Google Benchmark options]\n";
    return 1;
}
