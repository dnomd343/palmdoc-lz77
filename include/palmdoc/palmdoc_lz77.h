#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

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
    Balanced, ///< Bounded search with local improvements inside raw runs.
    Best,     ///< Full match search and dynamic programming for minimum encoded size.
};

/// Successful byte count including zero, with the highest 256 values reserved for errors.
using Result = std::uint64_t;

/// Errors returned by compression and decompression.
enum Error : Result {
    OutputTooSmall = UINT64_MAX - 0, ///< Output capacity is insufficient.
    MalformedInput = UINT64_MAX - 1, ///< The compressed stream is malformed.
};

/// Return true if result is an error code rather than a successful byte count.
[[nodiscard]] constexpr bool is_error(const Result result) noexcept {
    return result >= UINT64_MAX - 255;
}

namespace impl {

// PalmDOC token and sliding-window limits.
inline constexpr unsigned kLengthBits = 3;
inline constexpr unsigned kMinMatchLength = 3;
inline constexpr unsigned kMaxMatchLength = kMinMatchLength + (1u << kLengthBits) - 1;
inline constexpr unsigned kMaxRawLength = 8;
inline constexpr std::size_t kWindowSize = 1u << 11;
inline constexpr std::size_t kMaxDistance = kWindowSize - 1;
inline constexpr std::uint32_t kInvalidPos = UINT32_MAX; // position chain terminator

// Candidate match before token selection.
struct Match {
    std::uint16_t distance;
    Byte length; // zero if no match
};

// Multiplicative hash with a width-specific constant.
template <typename T>
    requires(std::same_as<T, std::uint32_t> || std::same_as<T, std::uint64_t>)
constexpr T hash_key(const T k) noexcept {
    if constexpr (std::same_as<T, std::uint32_t>)
        return k * UINT32_C(0x9e3779b1);
    else
        return k * UINT64_C(0x9e3779b97f4a7c15);
}

// Test whether a byte can be encoded as a literal.
constexpr bool is_literal(const Byte c) noexcept {
    return c == 0 || (c >= 9 && c < 128);
}

// Test whether the valid input position starts a space followed by a byte in 64..127.
constexpr bool is_space_pair(const Input data, const std::size_t pos) noexcept {
    return data[pos] == 32 && pos + 1 < data.size() && data[pos + 1] >= 64 && data[pos + 1] < 128;
}

// Emit 1..8 raw bytes and a length prefix into bytes.size() + 1 writable bytes, advancing out.
inline void write_raw(Byte *&out, const Input bytes) noexcept {
    *out++ = static_cast<Byte>(bytes.size());
    std::memcpy(out, bytes.data(), bytes.size());
    out += bytes.size();
}

// Emit length 3..10 and distance 1..2047 into two writable bytes, advancing out.
inline void write_reference(Byte *&out, const unsigned length, const unsigned distance) noexcept {
    const unsigned code = 0x8000 | (distance << kLengthBits) | (length - kMinMatchLength);
    *out++ = static_cast<Byte>(code >> 8);
    *out++ = static_cast<Byte>(code);
}

// Read a match key from three readable bytes.
constexpr std::uint32_t match_key(const Byte *p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16);
}

// Return the common prefix length within limit readable bytes, or zero for matches shorter than three.
// Requires limit >= 3 and current_key == match_key(current).
template <bool CompareTailWord, bool CheckFullWordFirst = true>
unsigned match_length(const Byte *candidate, const Byte *current, const unsigned limit,
                      const std::uint32_t current_key) noexcept {
    unsigned length = kMinMatchLength;
    if (std::endian::native != std::endian::little || limit < 8) [[unlikely]] {
        if (match_key(candidate) != current_key) return 0;
    } else {
        std::uint64_t a, b;
        std::memcpy(&a, candidate, sizeof(a));
        std::memcpy(&b, current, sizeof(b));
        const auto different = a ^ b;
        if constexpr (CheckFullWordFirst) {
            if (different != 0) {
                const auto matched = static_cast<unsigned>(std::countr_zero(different) / 8);
                return matched < kMinMatchLength ? 0 : matched;
            }
        } else {
            if (different & UINT64_C(0xffffff)) return 0;
            if (different != 0) return static_cast<unsigned>(std::countr_zero(different) / 8);
        }
        length = 8;
        if (CompareTailWord && limit == kMaxMatchLength) {
            std::uint16_t tail_a, tail_b;
            std::memcpy(&tail_a, candidate + 8, sizeof(tail_a));
            std::memcpy(&tail_b, current + 8, sizeof(tail_b));
            const auto tail_difference = static_cast<std::uint16_t>(tail_a ^ tail_b);
            return 8 + static_cast<unsigned>(std::countr_zero(tail_difference) / 8);
        }
    }
    while (length < limit && candidate[length] == current[length]) {
        ++length;
    }
    return length;
}

// Greedy encoder with a fixed-size history, HashSlots buckets, and up to SearchBudget visits per search.
// SearchRawRuns enables searches within raw runs, with suffix-only probing when disabled.
template <std::size_t HashSlots, unsigned SearchBudget, bool SearchRawRuns>
class GreedyCompressor {
    static_assert(std::has_single_bit(HashSlots), "HashSlots must be a nonzero power of two");
    static constexpr unsigned kHashBits = std::countr_zero(HashSlots);
    static_assert(kHashBits <= 32, "HashSlots must fit the 32-bit hash space");

    std::array<std::uint32_t, HashSlots> heads_ {};
    std::array<std::uint32_t, kWindowSize> previous_ {};

    // Newest position for this key's bucket.
    std::uint32_t &head(const std::uint32_t k) noexcept {
        if constexpr (HashSlots == 1)
            return heads_[0];
        else
            return heads_[hash_key(k) >> (32 - kHashBits)];
    }

    // Index a position when at least three input bytes remain.
    void insert(const Input data, const std::size_t pos) noexcept {
        if (pos + kMinMatchLength > data.size()) return;
        auto &bucket_head = head(match_key(data.data() + pos));
        previous_[pos & kMaxDistance] = bucket_head;
        bucket_head = static_cast<std::uint32_t>(pos);
    }

    // Index [begin, end), batching loads where the input bounds permit.
    void insert_range(const Input data, std::size_t begin, const std::size_t end) noexcept {
        if constexpr (std::endian::native == std::endian::little) {
            // Four-byte loads need one readable byte beyond each three-byte key.
            if (end + kMinMatchLength <= data.size()) {
                for (; begin < end; ++begin) {
                    std::uint32_t word;
                    std::memcpy(&word, data.data() + begin, sizeof(word));
                    auto &bucket_head = head(word & UINT32_C(0xffffff));
                    previous_[begin & kMaxDistance] = bucket_head;
                    bucket_head = static_cast<std::uint32_t>(begin);
                }
                return;
            }
        }
        for (; begin < end; ++begin) {
            insert(data, begin);
        }
    }

    // Index this position and search earlier candidates within the visit budget.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    Match find_insert(const Input data, const std::size_t pos, const unsigned limit) noexcept {
        if (pos + kMinMatchLength > data.size()) return {};
        Match best {};
        const auto current_key = match_key(data.data() + pos);
        auto &bucket_head = head(current_key);
        auto candidate = bucket_head;
        previous_[pos & kMaxDistance] = candidate;
        bucket_head = static_cast<std::uint32_t>(pos);

        const unsigned max_len = static_cast<unsigned>(std::min<std::size_t>(limit, data.size() - pos));
        for (unsigned visited = 0; (!SearchRawRuns || candidate != kInvalidPos) && visited < SearchBudget; ++visited) {
            // The invalid position produces an out-of-window distance even on 32-bit targets.
            const auto distance = static_cast<std::uint64_t>(pos) - candidate;
            if (distance > kMaxDistance) break;
            // A longer match must agree at the first byte after the current best match.
            if (data[candidate + best.length] == data[pos + best.length]) {
                const auto length =
                    match_length<false, SearchRawRuns>(&data[candidate], &data[pos], max_len, current_key);
                if (length > best.length) {
                    best = {.distance = static_cast<std::uint16_t>(distance), .length = static_cast<Byte>(length)};
                    if (length == max_len) break;
                }
            }
            candidate = previous_[candidate & kMaxDistance];
        }
        return best;
    }

    // Count up to eight consecutive non-literals starting at the first byte, which is a non-literal.
    static unsigned raw_length(const Input data) noexcept {
#if defined(__aarch64__) && defined(__ARM_NEON)
        if (data.size() >= kMaxRawLength) {
            const auto bytes = vld1_u8(data.data());
            // Signed comparison selects 9..127 while excluding bytes with the high bit set.
            const auto plain = vorr_u8(vceq_u8(bytes, vdup_n_u8(0)), vcgt_s8(vreinterpret_s8_u8(bytes), vdup_n_s8(8)));
            const uint8x8_t lanes = {0, 1, 2, 3, 4, 5, 6, 7};
            return vminv_u8(vbsl_u8(plain, lanes, vdup_n_u8(8)));
        }
#elif defined(__SSE2__)
        if (data.size() >= kMaxRawLength) {
            const auto bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(data.data()));
            // Signed comparison identifies literals 9..127 alongside the separate zero check.
            const auto plain =
                _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_setzero_si128()), _mm_cmpgt_epi8(bytes, _mm_set1_epi8(8)));
            const auto mask = static_cast<unsigned>(_mm_movemask_epi8(plain)); // bit 8 set by zeroed upper lanes
            return static_cast<unsigned>(std::countr_zero(mask));
        }
#endif
        unsigned length = 1;
        while (length < kMaxRawLength && length < data.size() && !is_literal(data[length])) {
            ++length;
        }
        return length;
    }

    // Greedily encode input using nonempty input and output buffers.
    template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::noinline, gnu::aligned(64)]]
#endif
    Result compress_impl(const Input data, const Output output) noexcept {
        Byte *out = output.data();
        const Byte *end = nullptr;
        if constexpr (CheckOutput) end = out + output.size();
        std::size_t i = 0;
        while (i < data.size()) {
            const auto start = i;
            if (const auto [distance, length] = find_insert(data, i, kMaxMatchLength); length >= kMinMatchLength) {
                if (CheckOutput && end - out < 2) return Error::OutputTooSmall;
                write_reference(out, length, distance);
                i += length;
            } else if (is_space_pair(data, i)) {
                if (CheckOutput && out == end) return Error::OutputTooSmall;
                *out++ = data[i + 1] ^ 128;
                i += 2;
            } else if (is_literal(data[i])) {
                if (CheckOutput && out == end) return Error::OutputTooSmall;
                *out++ = data[i++];
            } else if constexpr (SearchRawRuns) {
                i = start + raw_length(data.subspan(start));
                const auto run_length = static_cast<unsigned>(i - start);
                unsigned best_cost = run_length + 1;
                unsigned split = 0;
                Match best {};

                // Keep matches within this raw run to preserve subsequent tokens.
                for (auto pos = start + 1; pos < i; ++pos) {
                    const auto prefix = static_cast<unsigned>(pos - start);
                    if (const auto remaining = static_cast<unsigned>(i - pos); remaining >= kMinMatchLength) {
                        const auto match = find_insert(data, pos, remaining);
                        if (match.length < kMinMatchLength) continue;
                        const unsigned suffix = remaining - match.length;
                        if (const unsigned cost = prefix + 1 + 2 + (suffix ? suffix + 1 : 0); cost < best_cost) {
                            best_cost = cost;
                            best = match;
                            split = prefix;
                        }
                    } else {
                        insert(data, pos);
                    }
                }
                if (CheckOutput && static_cast<std::size_t>(end - out) < best_cost) return Error::OutputTooSmall;
                if (best.length >= kMinMatchLength) {
                    write_raw(out, data.subspan(start, split));
                    write_reference(out, best.length, best.distance);
                    if (const auto suffix = run_length - split - best.length) {
                        write_raw(out, data.subspan(i - suffix, suffix));
                    }
                } else {
                    write_raw(out, data.subspan(start, run_length));
                }
                continue; // raw-run positions already indexed
            } else {
                i = start + raw_length(data.subspan(start));
                Match tail {};
                if (i - start > kMinMatchLength) {
                    insert_range(data, start + 1, i - kMinMatchLength);
                    tail = find_insert(data, i - kMinMatchLength, kMinMatchLength);
                    insert_range(data, i - 2, i);
                } else {
                    insert_range(data, start + 1, i);
                }
                // A suffix reference saves one byte without moving the raw-run boundary.
                const auto prefix = i - start - (tail.length ? kMinMatchLength : 0);
                if constexpr (CheckOutput) {
                    if (static_cast<std::size_t>(end - out) <= prefix + (tail.length ? 2 : 0))
                        return Error::OutputTooSmall;
                }
                write_raw(out, data.subspan(start, prefix));
                if (tail.length) write_reference(out, kMinMatchLength, tail.distance);
                continue;
            }
            if constexpr (SearchRawRuns) {
                insert_range(data, start + 1, i);
            } else if (i > start + 1) {
                // Index the last two positions without reinserting the token start.
                if (i - start > 2) insert(data, i - 2);
                insert(data, i - 1);
            }
        }
        return static_cast<Result>(out - output.data());
    }

    static constexpr std::size_t compress_bound(const std::size_t size) noexcept {
        return size + size / 2 + (size % 2 != 0);
    }

public:
    /// Compress non-overlapping buffers with exclusive context access.
    /// Require data.size() <= min(UINT32_MAX, PTRDIFF_MAX) and output.size() <= PTRDIFF_MAX.
    /// Without output capacity checks, N + ceil(N / 2) output bytes suffice for N input bytes.
    template <bool CheckOutput>
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (data.empty()) return {};
        if (CheckOutput && output.empty()) return Error::OutputTooSmall;
        heads_.fill(kInvalidPos);
        return compress_impl<CheckOutput>(data, output);
    }

    /// Compress into the supplied buffer and report insufficient space.
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (output.size() < compress_bound(data.size())) [[unlikely]]
            return compress<true>(data, output);
        return compress<false>(data, output);
    }
};

// Select tokens by dynamic programming and reuse workspace across compression calls.
class BestCompressor {
    static constexpr std::size_t kCostWindow = std::bit_ceil(std::size_t {kMaxMatchLength + 1});
    static constexpr std::uint32_t kUnreachableCost = UINT32_MAX / 2; // above every valid input cost
    static constexpr unsigned kChainSwitchVisits = 64;
    static constexpr std::uint64_t kSwitchWorkPerByte = 8;
    static constexpr unsigned kPrefixBucketBits = 10;

    // Internal DP choices, distinct from PalmDOC wire tags.
    enum class TokenKind : Byte {
        Literal,   // one literal (0 or 9..127) in one output byte
        SpacePair, // space followed by 64..127 in one output byte
        Raw,       // length byte followed by 1..8 raw bytes
        Reference, // two-byte reference for length 3..10 and distance 1..2047
    };

    // Reuse each position's longest-match storage for its selected token.
    struct ParseEntry {
        std::uint16_t code = 0;

        constexpr ParseEntry() noexcept = default;

        constexpr explicit ParseEntry(const Match match) noexcept
            : code(static_cast<std::uint16_t>((match.distance << 4) | match.length)) {}

        [[nodiscard]] constexpr unsigned distance() const noexcept {
            return (code >> 4) & 0x7ff;
        }

        [[nodiscard]] constexpr unsigned length() const noexcept {
            return code & 0x0f;
        }

        [[nodiscard]] constexpr TokenKind kind() const noexcept {
            return code & 0x8000 ? TokenKind::Reference : static_cast<TokenKind>(static_cast<Byte>(code) >> 4);
        }

        // Store byte-sized choices directly or tag references with bit 15 while retaining their distance.
        constexpr void select(const Byte choice) noexcept {
            if ((choice & 0xf0) == encode_choice(TokenKind::Reference, 0)) {
                code = static_cast<std::uint16_t>(0x8000 | (distance() << 4) | (choice & 0x0f));
                return;
            }
            code = choice;
        }

        // Choices pack the token kind in the high nibble and the length in the low nibble.
        static constexpr Byte encode_choice(const TokenKind kind, const unsigned length) noexcept {
            return static_cast<Byte>((static_cast<unsigned>(kind) << 4) | length);
        }
    };

    static_assert(std::is_trivially_copyable_v<ParseEntry> && std::is_standard_layout_v<ParseEntry>);
    static_assert(sizeof(ParseEntry) == sizeof(std::uint16_t));

    // Store bucket heads and chain links for one prefix length.
    struct PrefixIndex {
        std::array<std::uint32_t, 1u << kPrefixBucketBits> heads; // latest position per bucket
        std::array<std::uint16_t, kWindowSize> previous; // backward distances with zero as the chain terminator
    };

    std::array<std::uint32_t, 4096> heads_ {};
    std::array<std::uint32_t, kWindowSize> previous_ {};
    std::vector<ParseEntry> entries_;
    std::vector<PrefixIndex> prefixes_;

    // Retain constructed workspace elements across smaller calls.
    template <typename T>
    static void grow(std::vector<T> &storage, const std::size_t size) noexcept {
        if (storage.size() < size) storage.resize(size);
    }

    // Newest position for this key's bucket.
    std::uint32_t &head(const std::uint32_t k) noexcept {
        return heads_[hash_key(k) >> 20];
    }

    // Index the position and search the chain, returning false to switch to prefix indexes.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    bool find_best(const Input data, const std::size_t pos, Match &best, std::uint64_t &search_work) noexcept {
        if (pos + kMinMatchLength > data.size()) return true;
        const auto current_key = match_key(data.data() + pos);
        auto &bucket_head = head(current_key);
        auto candidate = bucket_head;
        previous_[pos & kMaxDistance] = candidate;
        bucket_head = static_cast<std::uint32_t>(pos);

        const auto max_len = static_cast<unsigned>(std::min<std::size_t>(kMaxMatchLength, data.size() - pos));
        unsigned visited = 0;
        while (candidate != kInvalidPos) {
            const auto distance = pos - candidate;
            if (distance > kMaxDistance) break;
            // Switch after 64 candidates only when accumulated search work also exceeds the threshold.
            if (visited++ == kChainSwitchVisits && search_work > pos * kSwitchWorkPerByte) return false;

            // Reject candidates that differ at the first byte beyond the current match.
            if (data.subspan(candidate)[best.length] == data[pos + best.length]) {
                const auto length = match_length<true>(&data[candidate], &data[pos], max_len, current_key);
                if (length > best.length) {
                    best = {.distance = static_cast<std::uint16_t>(distance), .length = static_cast<Byte>(length)};
                    if (length == max_len) break;
                }
            }
            candidate = previous_[candidate & kMaxDistance];
        }
        search_work += visited;
        return true;
    }

    // Hash Length readable bytes (3..10) into a prefix-index bucket.
    template <unsigned Length>
        requires(Length >= kMinMatchLength && Length <= kMaxMatchLength)
    static std::size_t prefix_bucket(const Byte *data) noexcept {
        std::uint64_t prefix = 0;
        std::memcpy(&prefix, data, std::min(Length, 8u));
        if constexpr (Length > 8) {
            std::uint16_t tail = 0;
            std::memcpy(&tail, data + 8, Length - 8);
            prefix ^= hash_key(static_cast<std::uint64_t>(tail));
        }
        return hash_key(prefix) >> (64 - kPrefixBucketBits);
    }

    // Index this prefix and skip searches for longer prefixes if no match is found.
    template <unsigned Length>
    void extend_match(const Input data, const std::size_t pos, Match &best, bool &search) noexcept {
        if (pos + Length > data.size()) return;
        const auto bucket = prefix_bucket<Length>(data.data() + pos);
        auto &[heads, previous] = prefixes_[Length - kMinMatchLength];
        auto candidate = heads[bucket];
        const auto prev_distance = pos - candidate;
        previous[pos & kMaxDistance] = prev_distance <= kMaxDistance ? static_cast<std::uint16_t>(prev_distance) : 0;
        heads[bucket] = static_cast<std::uint32_t>(pos);

        if (!search) return; // index-only mode for seeding history
        while (candidate != kInvalidPos) {
            const auto distance = pos - candidate;
            if (distance > kMaxDistance) break;
            if (std::memcmp(data.data() + candidate, data.data() + pos, Length) == 0) {
                best = {.distance = static_cast<std::uint16_t>(distance), .length = Length};
                return;
            }
            const auto step = previous[candidate & kMaxDistance];
            if (step == 0) break;
            candidate -= step;
        }
        search = false;
    }

    // Index every available prefix length and optionally search for the longest match.
    Match find_longest(const Input data, const std::size_t pos, bool search) noexcept {
        Match best {};
        extend_match<3>(data, pos, best, search);
        extend_match<4>(data, pos, best, search);
        extend_match<5>(data, pos, best, search);
        extend_match<6>(data, pos, best, search);
        extend_match<7>(data, pos, best, search);
        extend_match<8>(data, pos, best, search);
        extend_match<9>(data, pos, best, search);
        extend_match<10>(data, pos, best, search);
        return best;
    }

    // Record the longest available match at every input position.
    void collect_matches(const Input data) noexcept {
        const auto n = data.size();
        grow(entries_, n);
        std::size_t pos = 0;
        std::uint64_t search_work = 0;
        for (; pos < n; ++pos) {
            Match best {};
            if (!find_best(data, pos, best, search_work)) break;
            entries_[pos] = ParseEntry {best};
        }
        if (pos == n) return;

        grow(prefixes_, kMaxMatchLength - kMinMatchLength + 1);
        for (auto &[heads, _] : prefixes_)
            heads.fill(kInvalidPos);
        // Seed the live window before continuing at the interrupted position.
        const auto begin = pos > kMaxDistance ? pos - kMaxDistance : 0;
        for (auto history = begin; history < pos; ++history)
            find_longest(data, history, false);
        for (; pos < n; ++pos)
            entries_[pos] = ParseEntry {find_longest(data, pos, true)};
    }

#if defined(__SSE4_1__)
    std::uint32_t select_tokens(const Input data) noexcept {
        if (compress_bound(data.size()) < UINT16_MAX) return select_tokens_simd<false>(data);
        return select_tokens_simd<true>(data);
    }

    // Keep the next ten suffix costs relative to a common base in two registers.
    template <bool Rebase>
    std::uint32_t select_tokens_simd(const Input data) noexcept {
        auto recent = _mm_insert_epi16(_mm_set1_epi16(-1), 0, 0);
        auto older = _mm_set1_epi16(-1);
        std::uint32_t base = 0;
        std::uint32_t next = 0;
        std::uint32_t after_next = UINT16_MAX;
        for (std::size_t i = data.size(); i-- > 0;) {
            std::uint32_t best = UINT32_MAX;
            Byte choice = 0;
            const auto consider = [&](const std::uint32_t token_cost, const unsigned length,
                                      const TokenKind kind) noexcept {
                choice = token_cost < best ? ParseEntry::encode_choice(kind, length) : choice;
                best = std::min(best, token_cost);
            };
            if (is_literal(data[i])) consider(1 + next, 1, TokenKind::Literal);
            if (is_space_pair(data, i)) consider(1 + after_next, 2, TokenKind::SpacePair);

            // Saturation keeps unreachable suffixes invalid. MINPOS breaks ties by first lane.
            const auto raw = _mm_adds_epu16(recent, _mm_setr_epi16(1, 2, 3, 4, 5, 6, 7, 8));
            const auto raw_min = _mm_minpos_epu16(raw);
            consider(_mm_extract_epi16(raw_min, 0) + 1, _mm_extract_epi16(raw_min, 1) + 1, TokenKind::Raw);
            if (entries_[i].length() >= kMinMatchLength) {
                const auto limit = _mm_set1_epi16(entries_[i].length());
                const auto invalid = _mm_cmpgt_epi16(_mm_setr_epi16(3, 4, 5, 6, 7, 8, 9, 10), limit);
                const auto refs = _mm_alignr_epi8(older, recent, 4);
                const auto ref_min = _mm_minpos_epu16(_mm_or_si128(refs, invalid));
                consider(_mm_extract_epi16(ref_min, 0) + 2, _mm_extract_epi16(ref_min, 1) + 3, TokenKind::Reference);
            }

            // Encoding any prefix of up to 16 bytes costs at most 32. Subtracting the
            // same offset from every lane preserves ordering and cannot underflow.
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
            entries_[i].select(choice);
        }
        return base + next;
    }
#else
    std::uint32_t select_tokens(const Input data) noexcept {
        // Duplicate the ring so SIMD loads stay contiguous across wraparound.
        std::array<std::uint32_t, kCostWindow * 2> costs;
        costs.fill(kUnreachableCost);
        costs[data.size() & (kCostWindow - 1)] = 0;
        costs[(data.size() & (kCostWindow - 1)) + kCostWindow] = 0;

        for (std::size_t i = data.size(); i-- > 0;) {
            const auto slot = i & (kCostWindow - 1);
            const auto *cost = costs.data() + slot;
            std::uint32_t best = UINT32_MAX;
            Byte choice = 0;
            // Equal costs keep the first candidate considered.
            const auto consider = [&](const std::uint32_t token_cost, const unsigned length,
                                      const TokenKind kind) noexcept {
                choice = token_cost < best ? ParseEntry::encode_choice(kind, length) : choice;
                best = std::min(best, token_cost);
            };
            if (is_literal(data[i])) consider(1 + cost[1], 1, TokenKind::Literal);
            if (is_space_pair(data, i)) consider(1 + cost[2], 2, TokenKind::SpacePair);

#if defined(__aarch64__) && defined(__ARM_NEON)
            // Fixed PalmDOC lengths: raw 1..8 and references 3..10, in two SIMD groups.
            const uint32x4_t lengths_a = {1, 2, 3, 4};
            const uint32x4_t lengths_b = {5, 6, 7, 8};
            const auto a = vaddq_u32(vld1q_u32(cost + 1), lengths_a);
            const auto b = vaddq_u32(vld1q_u32(cost + 5), lengths_b);
            if (const auto raw_min = vminvq_u32(vminq_u32(a, b)); raw_min + 1 < best) {
                const auto target = vdupq_n_u32(raw_min);
                const auto invalid = vdupq_n_u32(16); // above every valid raw length
                const auto lengths = vminq_u32(vbslq_u32(vceqq_u32(a, target), lengths_a, invalid),
                                               vbslq_u32(vceqq_u32(b, target), lengths_b, invalid));
                consider(raw_min + 1, vminvq_u32(lengths), TokenKind::Raw);
            }

            if (entries_[i].length() >= kMinMatchLength) {
                const uint32x4_t ref_a = {3, 4, 5, 6};
                const uint32x4_t ref_b = {7, 8, 9, 10};
                const auto limit = vdupq_n_u32(entries_[i].length());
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
            const auto raw_limit = std::min<std::size_t>(kMaxRawLength, data.size() - i);
            for (unsigned len = 1; len <= raw_limit; ++len) {
                consider(1 + len + cost[len], len, TokenKind::Raw);
            }
            for (unsigned len = kMinMatchLength; len <= entries_[i].length(); ++len) {
                consider(2 + cost[len], len, TokenKind::Reference);
            }
#endif

            costs[slot] = best;
            costs[slot + kCostWindow] = best;
            entries_[i].select(choice);
        }
        return costs[0];
    }
#endif

    // Emit selected tokens into output space sufficient for the complete DP cost.
    [[nodiscard]] Result emit_tokens(const Input data, Byte *output) const noexcept {
        const auto n = data.size();
        Byte *out = output;
        for (std::size_t i = 0; i < n;) {
            const auto entry = entries_[i];
            const auto len = entry.length();
            switch (entry.kind()) {
                case TokenKind::Literal:
                    *out++ = data[i];
                    break;
                case TokenKind::SpacePair:
                    *out++ = data[i + 1] ^ 128;
                    break;
                case TokenKind::Raw:
                    write_raw(out, data.subspan(i, len));
                    break;
                case TokenKind::Reference:
                    write_reference(out, len, entry.distance());
                    break;
#if defined(__GNUC__) || defined(__clang__)
                default:
                    __builtin_unreachable();
#endif
            }
            i += len;
        }
        return static_cast<Result>(out - output);
    }

    // Encode nonempty input using tokens selected by dynamic programming.
    template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::noinline]]
#endif
    Result compress_impl(const Input data, const Output output) noexcept {
        collect_matches(data);
        if (const auto size = select_tokens(data); CheckOutput && size > output.size()) return Error::OutputTooSmall;
        return emit_tokens(data, output.data());
    }

    static constexpr std::size_t compress_bound(const std::size_t size) noexcept {
        return size + size / 8 + (size % 8 != 0);
    }

public:
    /// Compress non-overlapping buffers with exclusive context access.
    /// Require data.size() <= UINT32_MAX / 4 - 8 and output.size() <= PTRDIFF_MAX.
    /// Without output capacity checks, N + ceil(N / 8) output bytes suffice for N input bytes.
    template <bool CheckOutput>
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (data.empty()) return {};
        if (CheckOutput && output.empty()) return Error::OutputTooSmall;
        heads_.fill(kInvalidPos);
        return compress_impl<CheckOutput>(data, output);
    }

    /// Compress into the supplied buffer and report insufficient space.
    [[nodiscard]] Result compress(const Input data, const Output output) noexcept {
        if (output.size() < compress_bound(data.size())) [[unlikely]]
            return compress<true>(data, output);
        return compress<false>(data, output);
    }
};

// Copy 3..10 possibly overlapping bytes using a valid distance and sufficient output space.
inline void copy_reference(Byte *const destination, const unsigned distance, const unsigned length) noexcept {
    const Byte *source = destination - distance;
    if (distance >= length) {
        // Fixed-size copies cover the reference without accessing bytes outside it.
        if (length >= 8) {
            std::memcpy(destination, source, 8);
            std::memcpy(destination + length - 2, source + length - 2, 2);
        } else if (length >= 4) {
            std::memcpy(destination, source, 4);
            std::memcpy(destination + length - 4, source + length - 4, 4);
        } else {
            std::memcpy(destination, source, 2);
            destination[2] = source[2];
        }
        return;
    }
#if defined(__aarch64__) || defined(__x86_64__)
    if (distance == 1) {
#if defined(__AVX2__)
        if (length >= 8) {
            const auto bytes = _mm_broadcastb_epi8(_mm_cvtsi32_si128(*source));
            std::memcpy(destination, &bytes, 8);
            std::memcpy(destination + length - 2, &bytes, 2);
            return;
        }
#endif
        std::memset(destination, *source, length);
        return;
    }
#endif
    // Copy forward byte by byte so overlapping references can reuse newly written bytes.
    for (unsigned j = 0; j < length; ++j) {
        destination[j] = source[j];
    }
}

// Decode tokens while validating input and optionally checking output capacity.
template <bool CheckOutput>
#if defined(__GNUC__) || defined(__clang__)
[[gnu::noinline, gnu::aligned(64)]]
#endif
[[nodiscard]] Result decompress(const Input data, const Output output) noexcept {
#if defined(__aarch64__)
    // Pad the unchecked entry to improve the literal loop's placement on AArch64.
    if constexpr (!CheckOutput) asm volatile("nop\nnop\nnop");
#endif
    Byte *out = output.data();
    std::size_t i = 0;
    std::size_t written = 0;
    while (i < data.size()) {
        auto limit = data.size();
        if constexpr (CheckOutput) {
            if (const auto remaining = output.size() - written; remaining < kMaxMatchLength) {
                if (data.size() - i > remaining / 5) return Error::OutputTooSmall;
            } else {
                // Earlier tokens expand by at most 5x, with ten bytes reserved for the final token.
                limit = i + std::min(data.size() - i, (remaining - kMaxMatchLength) / 5 + 1);
            }
        }
        do {
            if (const Byte c = data[i++]; is_literal(c)) {
                out[written++] = c;
            } else if (c < 128) {
                if (data.size() - i < c) return Error::MalformedInput;
#if defined(__x86_64__)
                const auto *source = data.data() + i;
                auto *destination = out + written;
                if (c >= 4) {
                    std::memcpy(destination, source, 4);
                    std::memcpy(destination + c - 4, source + c - 4, 4);
                } else if (c >= 2) {
                    std::memcpy(destination, source, 2);
                    destination[c - 1] = source[c - 1];
                } else {
                    *destination = *source;
                }
#else
                std::memcpy(out + written, data.data() + i, c);
#endif
                written += c;
                i += c;
            } else if (c >= 192) {
                out[written++] = 32;
                out[written++] = c ^ 128;
            } else {
                if (i == data.size()) return Error::MalformedInput;
                const unsigned code = ((static_cast<unsigned>(c) << 8) | data[i++]) & 0x3fff;
                const unsigned distance = code >> kLengthBits;
                const unsigned length = (code & ((1u << kLengthBits) - 1)) + kMinMatchLength;
                if (distance == 0 || distance > written) return Error::MalformedInput;
                copy_reference(out + written, distance, length);
                written += length;
            }
        } while (i < limit);
    }
    return written;
}

} // namespace impl

/// Greedy compressor with a suffix probe for raw runs.
using FastCompressor = impl::GreedyCompressor<4096, 5, false>;

/// Greedy compressor with bounded search inside raw runs.
using BalancedCompressor = impl::GreedyCompressor<8192, 8, true>;

/// Compressor that selects the minimum-cost encoding using dynamic programming.
using BestCompressor = impl::BestCompressor;

/// Decompress N input bytes into a non-overlapping buffer and validate the compressed input.
/// Without output capacity checks, N * 5 output bytes suffice for N input bytes.
/// Checked decoding can require up to 9 extra bytes beyond the decoded size, capped at N * 5 total.
template <bool CheckOutput>
[[nodiscard]] Result decompress(const Input data, const Output output) noexcept {
    return impl::decompress<CheckOutput>(data, output);
}

/// Decompress into a non-overlapping buffer and report malformed input or insufficient space.
[[nodiscard]] inline Result decompress(const Input data, const Output output) noexcept {
    if (data.size() > output.size() / 5) [[unlikely]]
        return decompress<true>(data, output);
    return decompress<false>(data, output);
}

} // namespace palmdoc
