#include <palmdoc/palmdoc_lz77.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

using namespace palmdoc;

template <class Codec>
std::vector<Byte> encode(Codec &codec, Input input) {
    std::vector<Byte> output(Codec::compress_bound(input.size()));
    const auto size = codec.compress(input, output);
    if (is_error(size)) throw std::runtime_error("compression failed");
    output.resize(size);
    return output;
}

int main(int argc, char **argv) {
    if (argc < 3) return EXIT_FAILURE;
    const std::filesystem::path directory = argv[1];
    std::filesystem::create_directories(directory);
    FastCompressor fast;
    BalancedCompressor balanced;
    BestCompressor best;
    for (int i = 2; i < argc; ++i) {
        const std::filesystem::path path = argv[i];
        std::ifstream file(path, std::ios::binary);
        if (!file) return EXIT_FAILURE;
        const std::vector<Byte> input(std::istreambuf_iterator<char>{file}, {});
        auto write = [&](const char *suffix, const std::vector<Byte> &output) {
            std::ofstream target(directory / (path.filename().string() + suffix), std::ios::binary);
            if (!output.empty()) target.write(reinterpret_cast<const char *>(output.data()), output.size());
            if (!target) throw std::runtime_error("fixture write failed");
        };
        write(".fast", encode(fast, input));
        write(".balanced", encode(balanced, input));
        write(".best", encode(best, input));
    }
}
