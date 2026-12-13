#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace palmdoc {

using Byte = std::uint8_t;
using Input = std::span<const Byte>;
using Output = std::span<Byte>;

/// Compression presets for different speed and size trade-offs.
enum class Level {
    Fast,     ///< Bounded search with greedy tokens and a raw-run suffix probe.
    Balanced, ///< Greedy compression with a higher search limit and match probes within raw runs.
    Best,     ///< Full match search and dynamic programming for minimum encoded block size.
};

/// Bytes written on success, with the highest 256 values reserved for errors.
using Result = std::uint64_t;

/// Errors returned by compression and decompression.
enum Error : Result {
    AllocationFailed = UINT64_MAX,   ///< Compression workspace allocation failed.
    InputTooLarge = UINT64_MAX - 1,  ///< Input length exceeds the supported limit.
    OutputTooSmall = UINT64_MAX - 2, ///< Output capacity is below the required minimum.

    TruncatedLiteralRun = UINT64_MAX - 16, ///< Fewer literal bytes remain than the run declares.
    TruncatedReference = UINT64_MAX - 17,  ///< The second byte of a back-reference is missing.
    InvalidDistance = UINT64_MAX - 18,     ///< Zero distance or a reference before the output start.
};

/// Test whether `result` is in the reserved error range.
[[nodiscard]] constexpr bool is_error(const Result result) noexcept {
    return result > UINT64_MAX - 256;
}

namespace impl {

// PalmDOC token and sliding-window limits.
inline constexpr unsigned kRefLengthBits = 3; // bits for length minus 3
inline constexpr unsigned kRefLengthMask = (1u << kRefLengthBits) - 1;
inline constexpr unsigned kMinMatchLength = 3;
inline constexpr unsigned kMaxMatchLength = kMinMatchLength + kRefLengthMask;
inline constexpr unsigned kMaxRawLength = 8;
inline constexpr std::size_t kWindowSize = 1u << 11; // slots in the position ring
inline constexpr std::size_t kMaxDistance = kWindowSize - 1;

// Candidate match before token selection.
struct Match {
    std::uint16_t distance;
    Byte length; // zero if no match
};

// Multiplicative hash with a width-specific constant.
template <typename T>
    requires(std::same_as<T, std::uint32_t> || std::same_as<T, std::uint64_t>)
[[nodiscard]] constexpr T hash_key(const T k) noexcept {
    if constexpr (std::same_as<T, std::uint32_t>)
        return k * UINT32_C(0x9e3779b1);
    else
        return k * UINT64_C(0x9e3779b97f4a7c15);
}

// Test whether a byte can be encoded as a literal.
[[nodiscard]] constexpr bool is_literal(const Byte c) noexcept {
    return c == 0 || (c >= 9 && c < 128);
}

// Test for a space followed by a byte in 64..127, assuming pos is in bounds.
[[nodiscard]] constexpr bool is_space_pair(const Input data, const std::size_t pos) noexcept {
    return data[pos] == 32 && pos + 1 < data.size() && data[pos + 1] >= 64 && data[pos + 1] < 128;
}

// Emit a length-prefixed run of 1..8 raw bytes, advancing out by bytes.size() + 1.
inline void write_raw(Byte *&out, const Input bytes) noexcept {
    *out++ = static_cast<Byte>(bytes.size());
    std::memcpy(out, bytes.data(), bytes.size());
    out += bytes.size();
}

// Emit length 3..10 and distance 1..2047 into two writable bytes, advancing out.
inline void write_reference(Byte *&out, const unsigned length, const unsigned distance) noexcept {
    const unsigned code = 0x8000 | (distance << kRefLengthBits) | (length - kMinMatchLength);
    *out++ = static_cast<Byte>(code >> 8);
    *out++ = static_cast<Byte>(code);
}

// Pack three readable bytes into a 24-bit match key.
[[nodiscard]] constexpr std::uint32_t match_key(const Byte *bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16);
}

// Return the common prefix length (0 for <3) given limit >= 3 bytes per input and current_key == match_key(current).
template <bool CompareTwoByteTail, bool CheckFullWordFirst = true>
[[nodiscard]] unsigned match_length(const Byte *candidate, const Byte *current, const unsigned limit,
                                    const std::uint32_t current_key) noexcept {
    unsigned length = kMinMatchLength;
    if (std::endian::native != std::endian::little || limit < 8) [[unlikely]] {
        if (match_key(candidate) != current_key) return 0;
    } else {
        std::uint64_t left, right;
        std::memcpy(&left, candidate, sizeof(left));
        std::memcpy(&right, current, sizeof(right));
        const auto diff = left ^ right;
        if constexpr (CheckFullWordFirst) {
            if (diff != 0) {
                const auto matched = static_cast<unsigned>(std::countr_zero(diff) / 8);
                return matched < kMinMatchLength ? 0 : matched;
            }
        } else {
            if (diff & UINT64_C(0xff'ff'ff)) return 0;
            if (diff != 0) return static_cast<unsigned>(std::countr_zero(diff) / 8);
        }
        length = 8;
        if (CompareTwoByteTail && limit == kMaxMatchLength) {
            std::uint16_t left_tail, right_tail;
            std::memcpy(&left_tail, candidate + 8, sizeof(left_tail));
            std::memcpy(&right_tail, current + 8, sizeof(right_tail));
            const auto tail_diff = static_cast<std::uint16_t>(left_tail ^ right_tail);
            return 8 + static_cast<unsigned>(std::countr_zero(tail_diff) / 8);
        }
    }
    while (length < limit && candidate[length] == current[length]) {
        ++length;
    }
    return length;
}

// Greedy encoder with 2^HashBits buckets, a MaxChainVisits cap per search, and interior or suffix-only raw-run probes.
template <unsigned HashBits, unsigned MaxChainVisits, bool ProbeRawInterior>
    requires(HashBits < 32)
class GreedyCompressor { // NOLINT(*member-init)
    static constexpr std::uint32_t kInvalidPos = UINT32_MAX;

    std::array<std::uint32_t, 1u << HashBits> heads_;
    std::array<std::uint32_t, kWindowSize> links_; // absolute predecessor positions

    // Head slot of the key's hash bucket.
    [[nodiscard]] std::uint32_t &head_for(const std::uint32_t key) noexcept {
        if constexpr (HashBits == 0)
            return heads_[0];
        else
            return heads_[hash_key(key) >> (32 - HashBits)];
    }

    // Index a position when at least three input bytes remain.
    void insert(const Input data, const std::size_t pos) noexcept {
        if (pos + kMinMatchLength > data.size()) return;
        auto &bucket_head = head_for(match_key(data.data() + pos));
        links_[pos & kMaxDistance] = bucket_head;
        bucket_head = static_cast<std::uint32_t>(pos);
    }

    // Index positions in [begin, end) with at least three input bytes left.
    void insert_range(const Input data, std::size_t begin, const std::size_t end) noexcept {
        if constexpr (std::endian::native == std::endian::little) {
            if (end + kMinMatchLength <= data.size()) { // last load reaches end + 2
                for (; begin < end; ++begin) {
                    std::uint32_t word {};
                    std::memcpy(&word, data.data() + begin, sizeof(word));
                    auto &bucket_head = head_for(word & UINT32_C(0xff'ff'ff));
                    links_[begin & kMaxDistance] = bucket_head;
                    bucket_head = static_cast<std::uint32_t>(begin);
                }
                return;
            }
        }
        for (; begin < end; ++begin) {
            insert(data, begin);
        }
    }

    // Find the longest match up to limit bytes (3..10) within the visit budget, indexing the position.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    [[nodiscard]] Match find_and_insert(const Input data, const std::size_t pos, const unsigned limit) noexcept {
        if (pos + kMinMatchLength > data.size()) return {};
        Match best {};
        const auto current_key = match_key(data.data() + pos);
        auto &bucket_head = head_for(current_key);
        auto candidate = bucket_head; // search from the old head
        links_[pos & kMaxDistance] = candidate;
        bucket_head = static_cast<std::uint32_t>(pos);

        const unsigned max_length = static_cast<unsigned>(std::min<std::size_t>(limit, data.size() - pos));
        for (unsigned visited = 0; (!ProbeRawInterior || candidate != kInvalidPos) && visited < MaxChainVisits;
             ++visited) {
            const auto distance = static_cast<std::uint64_t>(pos) - candidate; // sentinel wraps beyond the window
            if (distance > kMaxDistance) break;
            if (data[candidate + best.length] == data[pos + best.length]) { // next byte must match to extend
                const auto length =
                    match_length<false, ProbeRawInterior>(&data[candidate], &data[pos], max_length, current_key);
                if (length > best.length) {
                    best = {.distance = static_cast<std::uint16_t>(distance), .length = static_cast<Byte>(length)};
                    if (length == max_length) break;
                }
            }
            candidate = links_[candidate & kMaxDistance];
        }
        return best;
    }

    // Count up to eight leading non-literal bytes, assuming the first byte is a non-literal.
    [[nodiscard]] static unsigned raw_prefix_length(const Input data) noexcept {
        if (data.size() >= kMaxRawLength) {
            // In signed lanes, literals are zero or greater than 8.
#if defined(__aarch64__) && defined(__ARM_NEON)
            const auto bytes = vld1_u8(data.data());
            const auto plain = vorr_u8(vceq_u8(bytes, vdup_n_u8(0)), vcgt_s8(vreinterpret_s8_u8(bytes), vdup_n_s8(8)));
            const uint8x8_t lanes = {0, 1, 2, 3, 4, 5, 6, 7};
            return vminv_u8(vbsl_u8(plain, lanes, vdup_n_u8(8)));
#elif defined(__SSE2__)
            const auto bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(data.data()));
            const auto plain =
                _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_setzero_si128()), _mm_cmpgt_epi8(bytes, _mm_set1_epi8(8)));
            const auto mask = static_cast<unsigned>(_mm_movemask_epi8(plain)); // bit 8 caps the length
            return static_cast<unsigned>(std::countr_zero(mask));
#endif
        }

        unsigned length = 1;
        while (length < kMaxRawLength && length < data.size() && !is_literal(data[length])) {
            ++length;
        }
        return length;
    }

    // Encode input greedily using cleared hash buckets.
    template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::noinline, gnu::aligned(64)]]
#endif
    [[nodiscard]] Result compress_impl(const Input data, const Output output) noexcept {
        Byte *out = output.data();
        const Byte *end = nullptr;
        if constexpr (CheckOutput) end = out + output.size();
        std::size_t pos = 0;
        while (pos < data.size()) {
            const auto start = pos;
            const auto [distance, length] = find_and_insert(data, pos, kMaxMatchLength);
            if (length >= kMinMatchLength) {
                if (CheckOutput && end - out < 2) return Error::OutputTooSmall;
                write_reference(out, length, distance);
                pos += length;
            } else if (is_space_pair(data, pos)) {
                if (CheckOutput && out == end) return Error::OutputTooSmall;
                *out++ = data[pos + 1] ^ 128;
                pos += 2;
            } else if (is_literal(data[pos])) {
                if (CheckOutput && out == end) return Error::OutputTooSmall;
                *out++ = data[pos++];
            } else if constexpr (ProbeRawInterior) {
                pos = start + raw_prefix_length(data.subspan(start));
                const auto run_length = static_cast<unsigned>(pos - start);
                unsigned best_cost = run_length + 1;
                unsigned split = 0;
                Match best {};

                // Limit matches to this raw run to keep the next token's start fixed.
                for (auto probe_pos = start + 1; probe_pos < pos; ++probe_pos) {
                    const auto prefix = static_cast<unsigned>(probe_pos - start);
                    if (const auto remaining = static_cast<unsigned>(pos - probe_pos); remaining >= kMinMatchLength) {
                        const auto match = find_and_insert(data, probe_pos, remaining);
                        if (match.length < kMinMatchLength) continue;
                        const unsigned suffix = remaining - match.length;
                        if (const unsigned cost = prefix + 1 + 2 + (suffix ? suffix + 1 : 0); cost < best_cost) {
                            best_cost = cost;
                            best = match;
                            split = prefix;
                        }
                    } else {
                        insert(data, probe_pos);
                    }
                }
                if (CheckOutput && static_cast<std::size_t>(end - out) < best_cost) return Error::OutputTooSmall;
                if (best.length >= kMinMatchLength) {
                    write_raw(out, data.subspan(start, split));
                    write_reference(out, best.length, best.distance);
                    if (const auto suffix = run_length - split - best.length) {
                        write_raw(out, data.subspan(pos - suffix, suffix));
                    }
                } else {
                    write_raw(out, data.subspan(start, run_length));
                }
                continue; // raw run already indexed
            } else {
                pos = start + raw_prefix_length(data.subspan(start));
                Match tail {};
                if (pos - start > kMinMatchLength) {
                    insert_range(data, start + 1, pos - kMinMatchLength);
                    tail = find_and_insert(data, pos - kMinMatchLength, kMinMatchLength);
                    insert_range(data, pos - 2, pos);
                } else {
                    insert_range(data, start + 1, pos);
                }

                // A suffix reference saves one byte and preserves the run boundary.
                const auto prefix = pos - start - (tail.length ? kMinMatchLength : 0);
                if constexpr (CheckOutput) {
                    if (static_cast<std::size_t>(end - out) <= prefix + (tail.length ? 2 : 0))
                        return Error::OutputTooSmall;
                }
                write_raw(out, data.subspan(start, prefix));
                if (tail.length) write_reference(out, kMinMatchLength, tail.distance);
                continue;
            }
            if constexpr (ProbeRawInterior) {
                insert_range(data, start + 1, pos);
            } else if (pos > start + 1) { // index up to two trailing positions
                if (pos - start > 2) insert(data, pos - 2);
                insert(data, pos - 1);
            }
        }
        return static_cast<Result>(out - output.data());
    }

    // Clear the hash buckets or return an early compression result.
    template <bool Check>
    [[nodiscard]] std::pair<bool, Result> compress_pre(const Input data, const Output output) noexcept {
        if constexpr (Check) {
            if (data.empty()) return {false, 0};
            if (data.size() > max_input_size()) [[unlikely]]
                return {false, Error::InputTooLarge};
            if (output.empty()) [[unlikely]]
                return {false, Error::OutputTooSmall};
        }
        heads_.fill(kInvalidPos);
        return {true, 0};
    }

public:
    GreedyCompressor() noexcept = default;
    GreedyCompressor(const GreedyCompressor &) = delete;
    GreedyCompressor &operator=(const GreedyCompressor &) = delete;
    GreedyCompressor(GreedyCompressor &&) = delete;
    GreedyCompressor &operator=(GreedyCompressor &&) = delete;

    /// Maximum supported input size in bytes.
    [[nodiscard]] static consteval std::size_t max_input_size() noexcept {
        constexpr std::size_t limit = PTRDIFF_MAX / 3 * 2 + (PTRDIFF_MAX % 3 == 2);
        return std::min<std::size_t>(UINT32_MAX, limit);
    }

    /// Upper bound on the compressed size in bytes.
    [[nodiscard]] static constexpr std::size_t compress_bound(const std::size_t size) noexcept {
        return size + size / 2 + (size % 2 != 0); // N + ⌈N / 2⌉
    }

    /// Compress into a non-overlapping buffer with exclusive context access, checking sizes when `Check` is true.
    /// Unchecked calls require an input size N within `max_input_size` and at least `compress_bound(N)` writable bytes.
    template <bool Check>
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (const auto [ready, result] = compress_pre<Check>(data, output); !ready) return result;
        return compress_impl<Check>(data, output);
    }

    /// Compress into a non-overlapping buffer with automatic size checks and exclusive context access.
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (const auto [ready, result] = compress_pre<true>(data, output); !ready) return result;
        if (output.size() < compress_bound(data.size())) [[unlikely]]
            return compress_impl<true>(data, output);
        return compress_impl<false>(data, output);
    }
};

// Find the longest match at each position and use dynamic programming to minimize encoded size.
template <unsigned HashBits, unsigned PrefixBucketBits>
    requires(HashBits > 0 && HashBits < 32 && PrefixBucketBits > 0 && PrefixBucketBits < 32)
class OptimalCompressor { // NOLINT(*member-init)
    static constexpr unsigned kChainSwitchVisits = 64;
    static constexpr std::uint64_t kSwitchVisitsPerByte = 8;
    static constexpr std::uint32_t kInvalidPos = UINT32_MAX;

    // Internal token kinds used by the optimal parser.
    enum class TokenKind : Byte {
        Literal,   // byte 0 or 9..127, stored directly
        SpacePair, // space followed by a byte in 64..127, encoded as one byte
        Raw,       // length byte followed by 1..8 raw bytes
        Reference, // two-byte back-reference with length 3..10 and distance 1..2047
    };

    // Store each position's longest match, then reuse the entry for its token choice.
    struct ParseEntry {
        std::uint16_t code;

        // Distance of the match or selected reference.
        [[nodiscard]] constexpr unsigned distance() const noexcept {
            return (code >> 4) & 0x7ff;
        }

        // Input length of the match or selected token.
        [[nodiscard]] constexpr unsigned length() const noexcept {
            return code & 0x0f;
        }

        // Kind of the token chosen during dynamic programming.
        [[nodiscard]] constexpr TokenKind kind() const noexcept {
            if (code & 0x8000) {
                return TokenKind::Reference;
            }
            return static_cast<TokenKind>(static_cast<Byte>(code) >> 4);
        }

        // Store the choice, tagging references with bit 15 and retaining their distance.
        constexpr void store_choice(const Byte choice) noexcept {
            if ((choice & 0xf0) != encode_choice(TokenKind::Reference, 0)) {
                code = choice;
                return;
            }
            code = static_cast<std::uint16_t>(0x8000 | (distance() << 4) | (choice & 0x0f));
        }

        // Pack the match distance and length into an entry.
        [[nodiscard]] static constexpr ParseEntry from_match(const Match match) noexcept {
            return {static_cast<std::uint16_t>((match.distance << 4) | match.length)};
        }

        // Pack the kind in the high nibble and input length (0..15) in the low nibble.
        [[nodiscard]] static constexpr Byte encode_choice(const TokenKind kind, const unsigned length) noexcept {
            return static_cast<Byte>((static_cast<unsigned>(kind) << 4) | length);
        }
    };

    static_assert(std::is_trivially_copyable_v<ParseEntry> && std::is_standard_layout_v<ParseEntry>);
    static_assert(sizeof(ParseEntry) == sizeof(std::uint16_t));

    struct EntryBuffer {
        std::unique_ptr<ParseEntry[]> data {};
        std::size_t capacity {};

        // Grow to the requested entry count if capacity is insufficient.
        [[nodiscard]] bool reserve(const std::size_t required) noexcept {
            if (required <= capacity) return true;
            auto *entries = new (std::nothrow) ParseEntry[required];
            if (!entries) return false;
            data.reset(entries);
            capacity = required;
            return true;
        }
    };

    // Hash chains for one prefix length.
    struct PrefixIndex {
        std::array<std::uint32_t, 1u << PrefixBucketBits> heads;
        std::array<std::uint16_t, kWindowSize> steps; // backward distances, zero ends the chain
    };

    std::array<std::uint32_t, 1u << HashBits> heads_;
    std::array<std::uint32_t, kWindowSize> links_; // absolute predecessor positions
    std::array<PrefixIndex, 1u << kRefLengthBits> prefixes_;
    EntryBuffer buffer_;

    // Head slot of the key's hash bucket.
    [[nodiscard]] std::uint32_t &head_for(const std::uint32_t key) noexcept {
        return heads_[hash_key(key) >> (32 - HashBits)];
    }

    // Index the position and search its chain, returning false to retry with prefix indexes.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    [[nodiscard]] bool try_search_chain(const Input data, const std::size_t pos, Match &best,
                                        std::uint64_t &chain_visits) noexcept {
        if (pos + kMinMatchLength > data.size()) return true;
        const auto current_key = match_key(data.data() + pos);
        auto &bucket_head = head_for(current_key);
        auto candidate = bucket_head;
        links_[pos & kMaxDistance] = candidate;
        bucket_head = static_cast<std::uint32_t>(pos);

        const auto max_length = static_cast<unsigned>(std::min<std::size_t>(kMaxMatchLength, data.size() - pos));
        unsigned visited = 0;
        while (candidate != kInvalidPos) {
            const auto distance = pos - candidate;
            if (distance > kMaxDistance) break;

            // Switch to prefix indexes at the visit threshold if prior searches exceeded the budget.
            if (visited++ == kChainSwitchVisits && chain_visits > pos * kSwitchVisitsPerByte) return false;
            if (data.subspan(candidate)[best.length] == data[pos + best.length]) { // next byte must match to extend
                const auto length = match_length<true>(&data[candidate], &data[pos], max_length, current_key);
                if (length > best.length) {
                    best = {.distance = static_cast<std::uint16_t>(distance), .length = static_cast<Byte>(length)};
                    if (length == max_length) break;
                }
            }
            candidate = links_[candidate & kMaxDistance];
        }
        chain_visits += visited;
        return true;
    }

    // Hash Length readable bytes (3..10) into a prefix-index bucket.
    template <unsigned Length>
        requires(Length >= kMinMatchLength && Length <= kMaxMatchLength)
    [[nodiscard]] static std::size_t prefix_bucket(const Byte *data) noexcept {
        std::uint64_t prefix = 0;
        std::memcpy(&prefix, data, std::min(Length, 8u));
        if constexpr (Length > 8) {
            std::uint16_t tail = 0;
            std::memcpy(&tail, data + 8, Length - 8);
            prefix ^= hash_key(static_cast<std::uint64_t>(tail));
        }
        return hash_key(prefix) >> (64 - PrefixBucketBits);
    }

    // Index the prefix and skip searches for longer prefixes if no match is found.
    template <unsigned Length>
    void probe_prefix(const Input data, const std::size_t pos, Match &best, bool &search) noexcept {
        if (pos + Length > data.size()) return;
        const auto bucket = prefix_bucket<Length>(data.data() + pos);
        auto &[heads, steps] = prefixes_[Length - kMinMatchLength];
        auto candidate = heads[bucket];
        const auto prev_distance = pos - candidate;
        steps[pos & kMaxDistance] = prev_distance <= kMaxDistance ? static_cast<std::uint16_t>(prev_distance) : 0;
        heads[bucket] = static_cast<std::uint32_t>(pos);

        if (!search) return;
        while (candidate != kInvalidPos) {
            const auto distance = pos - candidate;
            if (distance > kMaxDistance) break;
            if (std::memcmp(data.data() + candidate, data.data() + pos, Length) == 0) {
                best = {.distance = static_cast<std::uint16_t>(distance), .length = Length};
                return;
            }
            const auto step = steps[candidate & kMaxDistance];
            if (step == 0) break;
            candidate -= step;
        }
        search = false; // longer prefixes cannot match
    }

    // Index all available prefixes and return the longest match when searching is enabled.
    Match find_longest(const Input data, const std::size_t pos, bool search) noexcept {
        Match best {};
        probe_prefix<3>(data, pos, best, search);
        probe_prefix<4>(data, pos, best, search);
        probe_prefix<5>(data, pos, best, search);
        probe_prefix<6>(data, pos, best, search);
        probe_prefix<7>(data, pos, best, search);
        probe_prefix<8>(data, pos, best, search);
        probe_prefix<9>(data, pos, best, search);
        probe_prefix<10>(data, pos, best, search);
        return best;
    }

    // Record the longest available match at every input position.
    void collect_matches(const Input data, const std::span<ParseEntry> entries) noexcept {
        const auto n = data.size();
        std::size_t pos = 0;
        std::uint64_t chain_visits = 0;
        for (; pos < n; ++pos) {
            Match best {};
            if (!try_search_chain(data, pos, best, chain_visits)) break;
            entries[pos] = ParseEntry::from_match(best);
        }
        if (pos == n) return;

        // Rebuild the prefix indexes from the current window before resuming at pos.
        for (auto &[heads, _] : prefixes_)
            heads.fill(kInvalidPos);
        const auto begin = pos > kMaxDistance ? pos - kMaxDistance : 0;
        for (auto history = begin; history < pos; ++history)
            find_longest(data, history, false);

        for (; pos < n; ++pos)
            entries[pos] = ParseEntry::from_match(find_longest(data, pos, true));
    }

#if defined(__SSE4_1__)
    // Select tokens and return the minimum encoded size using 16-bit suffix costs with optional rebasing.
    template <bool Rebase>
    [[nodiscard]] static std::uint32_t select_tokens_simd(const Input data,
                                                          const std::span<ParseEntry> entries) noexcept {
        auto recent = _mm_insert_epi16(_mm_set1_epi16(-1), 0, 0);
        auto older = _mm_set1_epi16(-1);
        std::uint32_t base = 0;
        std::uint32_t next = 0;
        std::uint32_t after_next = UINT16_MAX;
        for (std::size_t pos = data.size(); pos-- > 0;) {
            std::uint32_t best = UINT32_MAX;
            Byte choice = 0;
            const auto consider = [&](const std::uint32_t token_cost, const unsigned length,
                                      const TokenKind kind) noexcept {
                choice = token_cost < best ? ParseEntry::encode_choice(kind, length) : choice;
                best = std::min(best, token_cost);
            };
            if (is_literal(data[pos])) consider(1 + next, 1, TokenKind::Literal);
            if (is_space_pair(data, pos)) consider(1 + after_next, 2, TokenKind::SpacePair);

            // Preserve the cost sentinel and prefer shorter raw runs on ties.
            const auto raw = _mm_adds_epu16(recent, _mm_setr_epi16(1, 2, 3, 4, 5, 6, 7, 8));
            const auto raw_min = _mm_minpos_epu16(raw);
            consider(_mm_extract_epi16(raw_min, 0) + 1, _mm_extract_epi16(raw_min, 1) + 1, TokenKind::Raw);
            if (entries[pos].length() >= kMinMatchLength) {
                const auto limit = _mm_set1_epi16(entries[pos].length());
                const auto invalid = _mm_cmpgt_epi16(_mm_setr_epi16(3, 4, 5, 6, 7, 8, 9, 10), limit);
                const auto refs = _mm_alignr_epi8(older, recent, 4);
                const auto ref_min = _mm_minpos_epu16(_mm_or_si128(refs, invalid));
                consider(_mm_extract_epi16(ref_min, 0) + 2, _mm_extract_epi16(ref_min, 1) + 3, TokenKind::Reference);
            }

            // Encoding up to 16 leading bytes adds at most 32 to the cost, so rebasing cannot underflow.
            constexpr std::uint32_t offset = 1u << 14;
            if (Rebase && best >= 2 * offset) [[unlikely]] {
                const auto delta = _mm_set1_epi16(offset);
                recent = _mm_sub_epi16(recent, delta);
                older = _mm_sub_epi16(older, delta);
                best -= offset;
                next -= offset;
                base += offset;
            }

            older = _mm_alignr_epi8(older, recent, 14);
            recent = _mm_insert_epi16(_mm_slli_si128(recent, 2), best, 0);
            after_next = next;
            next = best;
            entries[pos].store_choice(choice);
        }
        return base + next;
    }
#endif

    // Store the first token of an optimal encoding per suffix and return the full input's minimum encoded size.
    [[nodiscard]] static std::uint32_t select_tokens(const Input data, const std::span<ParseEntry> entries) noexcept {
#if defined(__SSE4_1__)
        if (compress_bound(data.size()) < UINT16_MAX) return select_tokens_simd<false>(data, entries);
        return select_tokens_simd<true>(data, entries);
#endif
        constexpr auto kCostSlots = std::bit_ceil(std::size_t {kMaxMatchLength + 1});
        constexpr std::uint32_t kUnreachableCost = UINT32_MAX / 2; // above every valid cost

        // Mirror the cost ring so SIMD loads can cross the wrap point.
        std::array<std::uint32_t, kCostSlots * 2> costs {};
        costs.fill(kUnreachableCost);
        costs[data.size() & (kCostSlots - 1)] = 0;
        costs[(data.size() & (kCostSlots - 1)) + kCostSlots] = 0;

        for (std::size_t pos = data.size(); pos-- > 0;) {
            const auto slot = pos & (kCostSlots - 1);
            const auto *cost = costs.data() + slot;
            std::uint32_t best = UINT32_MAX;
            Byte choice = 0;
            const auto consider = [&](const std::uint32_t token_cost, const unsigned length,
                                      const TokenKind kind) noexcept {
                choice = token_cost < best ? ParseEntry::encode_choice(kind, length) : choice; // first choice wins ties
                best = std::min(best, token_cost);
            };
            if (is_literal(data[pos])) consider(1 + cost[1], 1, TokenKind::Literal);
            if (is_space_pair(data, pos)) consider(1 + cost[2], 2, TokenKind::SpacePair);

#if defined(__aarch64__) && defined(__ARM_NEON)
            // Split the eight possible raw lengths into two SIMD vectors.
            const uint32x4_t lengths_a = {1, 2, 3, 4};
            const uint32x4_t lengths_b = {5, 6, 7, 8};
            const auto a = vaddq_u32(vld1q_u32(cost + 1), lengths_a);
            const auto b = vaddq_u32(vld1q_u32(cost + 5), lengths_b);
            if (const auto raw_min = vminvq_u32(vminq_u32(a, b)); raw_min + 1 < best) {
                const auto target = vdupq_n_u32(raw_min);
                const auto invalid = vdupq_n_u32(16); // ignore lengths with higher costs
                const auto lengths = vminq_u32(vbslq_u32(vceqq_u32(a, target), lengths_a, invalid),
                                               vbslq_u32(vceqq_u32(b, target), lengths_b, invalid));
                consider(raw_min + 1, vminvq_u32(lengths), TokenKind::Raw);
            }

            if (entries[pos].length() >= kMinMatchLength) {
                const uint32x4_t ref_a = {3, 4, 5, 6};
                const uint32x4_t ref_b = {7, 8, 9, 10};
                const auto limit = vdupq_n_u32(entries[pos].length());
                const auto invalid = vdupq_n_u32(kUnreachableCost);
                const auto ref_costs_a = vbslq_u32(vcleq_u32(ref_a, limit), vld1q_u32(cost + 3), invalid);
                const auto ref_costs_b = vbslq_u32(vcleq_u32(ref_b, limit), vld1q_u32(cost + 7), invalid);
                if (const auto ref_min = vminvq_u32(vminq_u32(ref_costs_a, ref_costs_b)); ref_min + 2 < best) {
                    const auto target = vdupq_n_u32(ref_min);
                    const auto lengths = vminq_u32(vbslq_u32(vceqq_u32(ref_costs_a, target), ref_a, invalid),
                                                   vbslq_u32(vceqq_u32(ref_costs_b, target), ref_b, invalid));
                    consider(ref_min + 2, vminvq_u32(lengths), TokenKind::Reference);
                }
            }
#else
            const auto raw_limit = std::min<std::size_t>(kMaxRawLength, data.size() - pos);
            for (unsigned len = 1; len <= raw_limit; ++len) {
                consider(1 + len + cost[len], len, TokenKind::Raw);
            }
            for (unsigned len = kMinMatchLength; len <= entries[pos].length(); ++len) {
                consider(2 + cost[len], len, TokenKind::Reference);
            }
#endif

            costs[slot] = best;
            costs[slot + kCostSlots] = best;
            entries[pos].store_choice(choice);
        }
        return costs[0];
    }

    // Emit the selected tokens into a buffer large enough for the encoded size.
    [[nodiscard]] static Result emit_tokens(const Input data, Byte *output,
                                            const std::span<const ParseEntry> entries) noexcept {
        const auto n = data.size();
        Byte *out = output;
        for (std::size_t pos = 0; pos < n;) {
            const auto entry = entries[pos];
            const auto len = entry.length();
            switch (entry.kind()) {
                case TokenKind::Literal:
                    *out++ = data[pos];
                    break;
                case TokenKind::SpacePair:
                    *out++ = data[pos + 1] ^ 128;
                    break;
                case TokenKind::Raw:
                    write_raw(out, data.subspan(pos, len));
                    break;
                case TokenKind::Reference:
                    write_reference(out, len, entry.distance());
                    break;
#if defined(__GNUC__) || defined(__clang__)
                default:
                    __builtin_unreachable();
#endif
            }
            pos += len;
        }
        return static_cast<Result>(out - output);
    }

    // Find matches and emit a minimum-size encoding using the prepared workspace.
    template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::noinline]]
#endif
    [[nodiscard]] Result compress_impl(const Input data, const Output output,
                                       const std::span<ParseEntry> entries) noexcept {
        collect_matches(data, entries);
        if (const auto size = select_tokens(data, entries); CheckOutput && size > output.size())
            return Error::OutputTooSmall;
        return emit_tokens(data, output.data(), entries);
    }

    // Prepare the workspace or return an early compression result.
    template <bool Check>
    [[nodiscard]] std::pair<bool, Result> compress_pre(const Input data, const Output output) noexcept {
        if constexpr (Check) {
            if (data.empty()) return {false, 0};
            if (data.size() > max_input_size()) [[unlikely]]
                return {false, Error::InputTooLarge};
            if (output.empty()) [[unlikely]]
                return {false, Error::OutputTooSmall};
        }
        if (!buffer_.reserve(data.size())) [[unlikely]]
            return {false, Error::AllocationFailed};
        heads_.fill(kInvalidPos);
        return {true, 0};
    }

public:
    OptimalCompressor() noexcept = default; // NOLINT(*member-init)
    OptimalCompressor(const OptimalCompressor &) = delete;
    OptimalCompressor &operator=(const OptimalCompressor &) = delete;
    OptimalCompressor(OptimalCompressor &&) = delete;
    OptimalCompressor &operator=(OptimalCompressor &&) = delete;

    /// Maximum supported input size in bytes.
    [[nodiscard]] static consteval std::size_t max_input_size() noexcept {
        constexpr std::size_t limit = PTRDIFF_MAX - PTRDIFF_MAX / 9 - (PTRDIFF_MAX % 9 != 0);
        return std::min<std::size_t>(UINT32_MAX / 4 - 8, limit);
    }

    /// Upper bound on the compressed size in bytes.
    [[nodiscard]] static constexpr std::size_t compress_bound(const std::size_t size) noexcept {
        return size + size / 8 + (size % 8 != 0); // N + ⌈N / 8⌉
    }

    /// Compress into a non-overlapping buffer with exclusive context access, checking sizes when `Check` is true.
    /// Unchecked calls require an input size N within `max_input_size` and at least `compress_bound(N)` writable bytes.
    template <bool Check>
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (const auto [ready, result] = compress_pre<Check>(data, output); !ready) return result;
        return compress_impl<Check>(data, output, {buffer_.data.get(), data.size()});
    }

    /// Compress into a non-overlapping buffer with automatic size checks and exclusive context access.
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (const auto [ready, result] = compress_pre<true>(data, output); !ready) return result;
        if (output.size() < compress_bound(data.size())) [[unlikely]]
            return compress_impl<true>(data, output, {buffer_.data.get(), data.size()});
        return compress_impl<false>(data, output, {buffer_.data.get(), data.size()});
    }
};

// Expand a valid back-reference into 3..10 writable bytes, allowing source and destination to overlap.
inline void copy_reference(Byte *dest, const unsigned distance, const unsigned length) noexcept {
    const Byte *source = dest - distance;
    if (distance >= length) {
        // Copy from both ends so fixed-size transfers stay within the reference.
        if (length >= 8) {
            std::memcpy(dest, source, 8);
            std::memcpy(dest + length - 2, source + length - 2, 2);
        } else if (length >= 4) {
            std::memcpy(dest, source, 4);
            std::memcpy(dest + length - 4, source + length - 4, 4);
        } else {
            std::memcpy(dest, source, 2);
            dest[2] = source[2];
        }
        return;
    }
    if (distance == 1) {
#if defined(__AVX2__)
        if (length >= 8) {
            const auto bytes = _mm_broadcastb_epi8(_mm_cvtsi32_si128(*source));
            std::memcpy(dest, &bytes, 8);
            std::memcpy(dest + length - 2, &bytes, 2);
            return;
        }
#endif
        std::memset(dest, *source, length);
        return;
    }

    // Copy forward so overlapping references can read newly written bytes.
    for (unsigned j = 0; j < length; ++j) {
        dest[j] = source[j];
    }
}

// Decode tokens while validating input and optionally checking output capacity.
template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
[[gnu::noinline, gnu::aligned(64)]]
#endif
[[nodiscard]] Result decompress(const Input data, const Output output) noexcept {
#if defined(__aarch64__)
    if constexpr (!CheckOutput) asm volatile("nop\nnop\nnop"); // shift the literal loop
#endif

    Byte *out = output.data();
    std::size_t pos = 0;
    std::size_t written = 0;
    while (pos < data.size()) {
        auto batch_limit = data.size();
        if constexpr (CheckOutput) {
            if (const auto remaining = output.size() - written; remaining < kMaxMatchLength) {
                if (data.size() - pos > remaining / 5) return Error::OutputTooSmall;
            } else {
                // Budget 10 bytes for the batch's last token and 5 per preceding input byte.
                batch_limit = pos + std::min(data.size() - pos, (remaining - kMaxMatchLength) / 5 + 1);
            }
        }

        do {
            if (const Byte lead = data[pos++]; is_literal(lead)) {
                out[written++] = lead;
            } else if (lead < 128) {
                if (data.size() - pos < lead) return Error::TruncatedLiteralRun;
#if defined(__x86_64__)
                const auto *source = data.data() + pos;
                auto *dest = out + written;
                if (lead >= 4) {
                    std::memcpy(dest, source, 4);
                    std::memcpy(dest + lead - 4, source + lead - 4, 4);
                } else if (lead >= 2) {
                    std::memcpy(dest, source, 2);
                    dest[lead - 1] = source[lead - 1];
                } else {
                    *dest = *source;
                }
#else
                std::memcpy(out + written, data.data() + pos, lead);
#endif
                written += lead;
                pos += lead;
            } else if (lead >= 192) {
                out[written++] = 32;
                out[written++] = lead ^ 128;
            } else {
                if (pos == data.size()) return Error::TruncatedReference;
                const unsigned code = ((static_cast<unsigned>(lead) << 8) | data[pos++]) & 0x3fff;
                const unsigned distance = code >> kRefLengthBits;
                const unsigned length = (code & kRefLengthMask) + kMinMatchLength;
                if (distance == 0 || distance > written) return Error::InvalidDistance;
                copy_reference(out + written, distance, length);
                written += length;
            }
        } while (pos < batch_limit);
    }
    return written;
}

} // namespace impl

/// Greedy compressor with a suffix probe for raw runs.
using FastCompressor = impl::GreedyCompressor<12, 5, false>;

/// Greedy compressor with bounded search inside raw runs.
using BalancedCompressor = impl::GreedyCompressor<13, 8, true>;

/// Compressor that minimizes encoded size using dynamic programming.
using BestCompressor = impl::OptimalCompressor<12, 10>;

/// Decompress into a non-overlapping buffer, checking sizes when `Check` is true.
/// Checked calls limit input to `PTRDIFF_MAX / 5` bytes and may need up to 9 bytes past the decoded size.
/// Unchecked calls need sufficient output space, and five times the input size suffices.
template <bool Check>
[[nodiscard]] Result decompress(const Input data, const Output output) noexcept {
    if (Check && data.size() > static_cast<std::size_t>(PTRDIFF_MAX) / 5) [[unlikely]]
        return Error::InputTooLarge;
    return impl::decompress<Check>(data, output);
}

/// Decompress into a non-overlapping buffer with automatic size checks.
[[nodiscard]] inline Result decompress(const Input data, const Output output) noexcept {
    if (data.size() > static_cast<std::size_t>(PTRDIFF_MAX) / 5) [[unlikely]]
        return Error::InputTooLarge;
    if (data.size() > output.size() / 5) [[unlikely]]
        return impl::decompress<true>(data, output);
    return impl::decompress<false>(data, output);
}

} // namespace palmdoc
