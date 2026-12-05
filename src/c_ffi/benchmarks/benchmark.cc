#include <benchmark/benchmark.h>
#include <palmdoc_lz77.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;
using Input = std::span<const unsigned char>;
using Output = std::span<unsigned char>;

using CompressFn = palmdoc_result (*)(palmdoc_cctx *, const void *, std::size_t, void *,
                                      std::size_t);
constexpr std::array kCompressionModes {
    std::pair {"compress-fast", palmdoc_compress_fast},
    std::pair {"compress-balanced", palmdoc_compress_balanced},
    std::pair {"compress-best", palmdoc_compress_best},
};

constexpr std::size_t output_capacity(const std::size_t input_size, const bool decode) noexcept {
    return (decode ? 5 : 2) * input_size;
}

struct Block {
    Bytes raw;
    Bytes packed;
    std::array<std::size_t, kCompressionModes.size()> compressed_sizes {};
};

struct CCodec {
    std::unique_ptr<palmdoc_cctx, decltype(&palmdoc_cctx_destroy)> ctx {nullptr, palmdoc_cctx_destroy};

    explicit CCodec(bool allocate = true) noexcept {
        if (allocate) ctx.reset(palmdoc_cctx_create());
    }

    palmdoc_result compress(Input input, Output output, CompressFn encode) noexcept {
        return encode(ctx.get(), input.data(), input.size(), output.data(), output.size());
    }

    static palmdoc_result decompress(Input input, Output output) noexcept {
        return palmdoc_decompress(input.data(), input.size(), output.data(), output.size());
    }

    bool valid() const noexcept {
        return ctx != nullptr;
    }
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

template <bool Decode, CompressFn Encode = palmdoc_compress_best>
void measure(benchmark::State &state, const Input input, const std::size_t raw_size,
             const std::size_t expected_size) noexcept {
    CCodec codec(!Decode);
    if (!Decode && !codec.valid()) {
        state.SkipWithError("cannot allocate context");
        return;
    }
    const auto capacity = output_capacity(input.size(), Decode);
    const auto storage = std::make_unique_for_overwrite<unsigned char[]>(capacity);
    const Output output {storage.get(), capacity};
    const auto invoke = [&]() noexcept {
        if constexpr (Decode)
            return codec.decompress(input, output);
        else
            return codec.compress(input, output, Encode);
    };

    // Allocate reusable codec workspace before the timed loop.
    const auto warmup = invoke();
    if (palmdoc_is_error(warmup) || warmup != expected_size) {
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
    Bytes restored;
    CCodec codec;
    if (!codec.valid()) return false;

    for (std::size_t index = 0; index < kCompressionModes.size(); ++index) {
        const auto level = kCompressionModes[index].second;
        const auto result = codec.compress(block.raw, packed, level);
        if (palmdoc_is_error(result)) return false;

        const auto stream = Input {packed}.first(result);

        restored.resize(output_capacity(result, true));
        const auto decoded = codec.decompress(stream, restored);
        if (palmdoc_is_error(decoded) || decoded != block.raw.size()) return false;
        if (!std::equal(block.raw.begin(), block.raw.end(), restored.begin())) return false;

        block.compressed_sizes[index] = result;
        if (index == kCompressionModes.size() - 1) {
            block.packed.assign(stream.begin(), stream.end());
        }
    }
    return true;
}

template <CompressFn Encode>
void register_compression(const std::string &prefix, const std::string &name, const std::shared_ptr<Block> &block,
                          std::size_t index) {
    const auto compress = [block, index](benchmark::State &state) noexcept {
        measure<false, Encode>(state, block->raw, block->raw.size(), block->compressed_sizes[index]);
    };
    benchmark::RegisterBenchmark(prefix + kCompressionModes[index].first + "/" + name, compress)
        ->UseRealTime()
        ->Unit(benchmark::kNanosecond);
}

void register_block(const std::string &prefix, const std::string &name, const std::shared_ptr<Block> &block) {
    register_compression<palmdoc_compress_fast>(prefix, name, block, 0);
    register_compression<palmdoc_compress_balanced>(prefix, name, block, 1);
    register_compression<palmdoc_compress_best>(prefix, name, block, 2);
    const auto decompress = [block](benchmark::State &state) noexcept {
        measure<true>(state, block->packed, block->raw.size(), block->raw.size());
    };
    benchmark::RegisterBenchmark(prefix + "decompress/" + name, decompress)
        ->UseRealTime()
        ->Unit(benchmark::kNanosecond);
}

void register_variants(const std::string &name, const std::shared_ptr<Block> &block) {
    register_block("c/", name, block);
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
         !error && it != std::filesystem::recursive_directory_iterator {}; it.increment(error)) {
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
        register_variants(name, block);
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

} // namespace

int main(const int argc, char **argv) noexcept {
    if (argc >= 2) return run_benchmarks(argc, argv);
    std::cerr << "usage: palmdoc_c_bench CORPUS_DIR [Google Benchmark options]\n";
    return 1;
}
