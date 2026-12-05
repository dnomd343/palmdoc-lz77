#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace palmdoc {

using Byte = std::uint8_t;
using Input = std::span<const Byte>;
using Output = std::span<Byte>;

/// Search effort and token selection; all levels produce the same PalmDOC format.
enum class Level {
    Fast,     ///< Bounded search with greedy tokens and a raw-run suffix probe.
    Balanced, ///< Bounded search with local improvements inside raw runs.
    Best,     ///< Full match search and dynamic programming for minimum encoded size.
};

/// History lookup strategy, independent of the compression level.
enum class Index {
    Chain,   ///< Hash buckets with linked candidate positions.
    Grouped, ///< Grouped full-key hash table with a position chain for each key.
};

/// Successful byte count, or an error in the highest 256 values. Zero is success.
/// Output buffers must have capacity below kErrorMin. Check is_error() before using a count.
using Result = std::uint64_t;
inline constexpr Result kErrorMin = UINT64_MAX - 255;

enum Error : Result {
    OutputTooSmall = UINT64_MAX,
    InvalidInput = UINT64_MAX - 1,
};

[[nodiscard]] constexpr bool is_error(const Result result) noexcept {
    return result >= kErrorMin;
}

namespace impl {

inline constexpr unsigned kLengthBits = 3;
inline constexpr unsigned kMinMatchLength = 3;
inline constexpr unsigned kMaxMatchLength = kMinMatchLength + (1u << kLengthBits) - 1;
inline constexpr unsigned kMaxRawLength = 8;
inline constexpr std::size_t kWindowSize = std::size_t{1} << 11;
inline constexpr std::size_t kMaxDistance = kWindowSize - 1;

static_assert(std::has_single_bit(kWindowSize));
static_assert(std::bit_width(kMaxDistance) + kLengthBits == 14);

class Compressor {
    static constexpr std::uint32_t kNil = std::numeric_limits<std::uint32_t>::max();

    static constexpr std::size_t kGroupWidth = 16;
    static constexpr Byte kEmptyControl = 0x80;
    static constexpr unsigned kFastSearchBudget = 5;
    static constexpr unsigned kSearchBudget = 16;
    static constexpr std::size_t kCostWindow = std::bit_ceil(std::size_t{kMaxMatchLength + 1});

    static_assert(std::has_single_bit(kGroupWidth));
    static_assert(kGroupWidth == 16); // SIMD control scans load exactly 16 bytes.
    static_assert(kMaxRawLength == 8 && kMaxMatchLength == 10 &&
                  kMinMatchLength == 3); // SIMD DP lanes encode the PalmDOC limits.
    static_assert(kMaxMatchLength <= 0x0f && kMaxRawLength <= 0x0f);
    std::array<std::uint32_t, 4096> heads_ {};
    // References reach back at most 2047 bytes; chain slots are reused every 2048 positions.
    std::array<std::uint32_t, kWindowSize> previous_ {};

    struct Match {
        std::uint16_t distance;
        Byte length;
        Byte unused;
    };

    // Pack matches only when storing them for the optimal parser.
    struct StoredMatch {
        // Eleven distance bits and four length bits; zero represents no match.
        std::uint16_t code = 0;

        constexpr StoredMatch() noexcept = default;

        constexpr explicit StoredMatch(const Match match) noexcept
            : code(static_cast<std::uint16_t>((match.distance << 4) | match.length)) {}

        [[nodiscard]] constexpr unsigned distance() const noexcept {
            return code >> 4;
        }

        [[nodiscard]] constexpr unsigned length() const noexcept {
            return code & 0x0f;
        }
    };

    static_assert(sizeof(StoredMatch) == sizeof(std::uint16_t));

    enum class TokenKind : Byte { Literal, SpacePair, Raw, Reference };

    // Choices pack the token kind in the high nibble and the length in the low nibble.
    static constexpr Byte encode_choice(const TokenKind kind, const unsigned length) noexcept {
        return static_cast<Byte>((static_cast<unsigned>(kind) << 4) | length);
    }

    static constexpr TokenKind choice_kind(const Byte choice) noexcept {
        return static_cast<TokenKind>(choice >> 4);
    }

    static constexpr unsigned choice_length(const Byte choice) noexcept {
        return choice & 0x0f;
    }

    std::vector<StoredMatch> matches_;
    std::vector<Byte> choices_;
    // Grouped hash index: 16-byte control groups, full keys, and per-key position chains.
    // Control bytes hold 7-bit hashtags or 0x80 for empty slots. Each call resets the active groups.
    // At least twice as many slots as input bytes keep empty slots available without deletions.
    std::vector<Byte> controls_;
    std::vector<std::uint32_t> keys_;
    std::vector<std::uint32_t> group_heads_;
    std::size_t mask_ = 0;

    static constexpr std::uint32_t key(const Byte *p) noexcept {
        return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
               (static_cast<std::uint32_t>(p[2]) << 16);
    }

    static constexpr std::uint32_t hash(const std::uint32_t k) noexcept {
        return k * UINT32_C(2654435761);
    }

    static unsigned first_equal(const Byte *p, const Byte value) noexcept {
#if defined(__ARM_NEON)
        const auto equal = vceqq_u8(vld1q_u8(p), vdupq_n_u8(value));
        const uint8x16_t lanes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        return vminvq_u8(vbslq_u8(equal, lanes, vdupq_n_u8(16)));
#elif defined(__SSE2__)
        const auto bits = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(p)), _mm_set1_epi8(static_cast<char>(value)))));
        return bits ? static_cast<unsigned>(std::countr_zero(bits)) : kGroupWidth;
#else
        for (unsigned i = 0; i < kGroupWidth; ++i) {
            if (p[i] == value) return i;
        }
        return kGroupWidth;
#endif
    }

    template <Index I>
    std::uint32_t &head(const std::uint32_t k) noexcept {
        const auto h = hash(k);
        if constexpr (I == Index::Chain) {
            return heads_[h >> 20];
        }
        const Byte tag = static_cast<Byte>(h >> 25);
        std::size_t group = (h & mask_) & ~(kGroupWidth - 1);
        for (;;) {
            unsigned lane = first_equal(controls_.data() + group, tag);
            for (; lane < kGroupWidth; ++lane) {
                if (const auto slot = group + lane; controls_[slot] == tag && keys_[slot] == k) {
                    return group_heads_[slot];
                }
            }
            lane = first_equal(controls_.data() + group, kEmptyControl);
            if (lane < kGroupWidth) {
                const auto slot = group + lane;
                controls_[slot] = tag;
                keys_[slot] = k;
                group_heads_[slot] = kNil;
                return group_heads_[slot];
            }
            group = (group + kGroupWidth) & mask_;
        }
    }

    // Keep constructed elements so smaller calls do not shrink or reinitialize the workspace.
    template <typename T>
    static void grow(std::vector<T> &storage, const std::size_t size) noexcept {
        if (storage.size() < size) storage.resize(size);
    }

    void prepare(const std::size_t n, const Index index, const Level level) noexcept {
        if (index != Index::Chain) {
            const auto capacity = std::bit_ceil(std::max(kGroupWidth, 2 * n));
            const auto workspace_size = std::max<std::size_t>(8192, capacity);
            grow(controls_, workspace_size);
            grow(keys_, workspace_size);
            grow(group_heads_, workspace_size);
            mask_ = capacity - 1;
        }
        if (level != Level::Fast && level != Level::Balanced) {
            const auto workspace_size = std::max<std::size_t>(4096, n);
            grow(matches_, workspace_size);
            grow(choices_, workspace_size);
        }
        if (index == Index::Chain)
            heads_.fill(kNil);
        else
            std::ranges::fill(std::span{controls_.data(), mask_ + 1}, kEmptyControl);
    }

    template <Index I>
    void insert(const Input data, const std::size_t pos) noexcept {
        if (pos + kMinMatchLength > data.size()) return;
        auto &h = head<I>(key(data.data() + pos));
        previous_[pos & kMaxDistance] = h;
        h = static_cast<std::uint32_t>(pos);
    }

    static unsigned match_length(const Byte *candidate, const Byte *current, const std::uint32_t current_key,
                                 const unsigned limit) noexcept {
        unsigned length = kMinMatchLength;
        if constexpr (std::endian::native == std::endian::little) {
            if (limit >= 8) {
                std::uint64_t a;
                std::uint64_t b;
                std::memcpy(&a, candidate, sizeof(a));
                std::memcpy(&b, current, sizeof(b));
                const auto different = a ^ b;
                if (different & UINT64_C(0xffffff)) return 0;
                if (different != 0) return static_cast<unsigned>(std::countr_zero(different) / 8);
                length = 8;
            } else if (key(candidate) != current_key) {
                return 0;
            }
        } else if (key(candidate) != current_key) {
            return 0;
        }
        while (length < limit && candidate[length] == current[length]) {
            ++length;
        }
        return length;
    }

    template <Index I, bool SkipCollisions = false>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    Match find_insert(const Input data, const std::size_t pos, const unsigned budget,
                      const unsigned limit = kMaxMatchLength) noexcept {
        Match best {};
        if (pos + kMinMatchLength > data.size()) return best;
        const auto k = key(data.data() + pos);
        auto &h = head<I>(k);
        auto candidate = h;
        previous_[pos & kMaxDistance] = candidate;
        h = static_cast<std::uint32_t>(pos);
        const unsigned max_len = static_cast<unsigned>(std::min<std::size_t>(limit, data.size() - pos));
        for (unsigned visited = 0; candidate != kNil && visited < budget;
             candidate = previous_[candidate & kMaxDistance], ++visited) {
            const auto distance = pos - candidate;
            if (distance > kMaxDistance) break;
            // All candidates strictly precede pos. Compare input bytes directly;
            // distance < length is a legal overlapping reference.
            unsigned length;
            // Keep collision rejection in the candidate loop for the balanced tier.
            if constexpr (SkipCollisions) {
                length = kMinMatchLength;
                if constexpr (std::endian::native == std::endian::little) {
                    if (max_len >= 8) {
                        std::uint64_t a, b;
                        std::memcpy(&a, data.data() + candidate, 8);
                        std::memcpy(&b, data.data() + pos, 8);
                        const auto different = a ^ b;
                        if (different & UINT64_C(0xffffff)) continue;
                        if (different) {
                            length = static_cast<unsigned>(std::countr_zero(different) / 8);
                        } else {
                            length = 8;
                            while (length < max_len && data[candidate + length] == data[pos + length])
                                ++length;
                        }
                    } else {
                        if (key(data.data() + candidate) != k) continue;
                        while (length < max_len && data[candidate + length] == data[pos + length])
                            ++length;
                    }
                } else {
                    if (key(data.data() + candidate) != k) continue;
                    while (length < max_len && data[candidate + length] == data[pos + length])
                        ++length;
                }
            } else {
                length = match_length(data.data() + candidate, data.data() + pos, k, max_len);
            }
            if (length > best.length) {
                best = Match {
                    .distance = static_cast<std::uint16_t>(distance),
                    .length = static_cast<Byte>(length),
                    .unused = 0
                };
                if (length == max_len) break;
            }
        }
        return best;
    }

    static constexpr bool literal(const Byte c) noexcept {
        return c == 0 || (c >= 9 && c < 128);
    }

    static constexpr bool space_pair(const Input data, const std::size_t pos) noexcept {
        return data[pos] == 32 && pos + 1 < data.size() && data[pos + 1] >= 64 && data[pos + 1] < 128;
    }

    // Caller supplies 1..8 bytes for a raw token.
    static void raw(Byte *&out, const Input bytes) noexcept {
        *out++ = static_cast<Byte>(bytes.size());
        std::memcpy(out, bytes.data(), bytes.size());
        out += bytes.size();
    }

    template <bool Fast = false>
    static unsigned raw_length(const Input data) noexcept {
#if defined(__ARM_NEON)
        if (data.size() >= kMaxRawLength) {
            const auto bytes = vld1_u8(data.data());
            const auto plain = vorr_u8(vceq_u8(bytes, vdup_n_u8(0)),
                                       vand_u8(vcge_u8(bytes, vdup_n_u8(9)), vclt_u8(bytes, vdup_n_u8(128))));
            const uint8x8_t lanes = {0, 1, 2, 3, 4, 5, 6, 7};
            return vminv_u8(vbsl_u8(plain, lanes, vdup_n_u8(8)));
        }
#elif defined(__SSE2__)
        if (Fast && data.size() >= kMaxRawLength) {
            const auto bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(data.data()));
            // Signed bytes above 8 are 9..127; zero is also a literal.
            const auto plain =
                _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_setzero_si128()), _mm_cmpgt_epi8(bytes, _mm_set1_epi8(8)));
            const auto mask = static_cast<unsigned>(_mm_movemask_epi8(plain));
            return static_cast<unsigned>(std::countr_zero(mask | 0x100u));
        }
#endif
        unsigned length = 1;
        while (length < kMaxRawLength && length < data.size() && !literal(data[length])) {
            ++length;
        }
        return length;
    }

    static void reference(Byte *&out, const unsigned length, const unsigned distance) noexcept {
        const unsigned code = 0x8000 | (distance << kLengthBits) | (length - kMinMatchLength);
        *out++ = static_cast<Byte>(code >> 8);
        *out++ = static_cast<Byte>(code);
    }

    template <Index I>
    void insert_range(const Input data, std::size_t begin, const std::size_t end) noexcept {
        if constexpr (std::endian::native == std::endian::little) {
            // Batch the bounds check and load overlapping keys in one word each.
            if (end + kMinMatchLength <= data.size()) {
                for (; begin < end; ++begin) {
                    std::uint32_t word;
                    std::memcpy(&word, data.data() + begin, sizeof(word));
                    auto &h = head<I>(word & UINT32_C(0xffffff));
                    previous_[begin & kMaxDistance] = h;
                    h = static_cast<std::uint32_t>(begin);
                }
                return;
            }
        }
        for (; begin < end; ++begin) {
            insert<I>(data, begin);
        }
    }

    template <Index I>
    Result fast(const Input data, const Output output) noexcept {
        Byte *out = output.data();
        const Byte *const end = out + output.size();
        std::size_t i = 0;
        while (i < data.size()) {
            const auto start = i;
            if (const auto match = find_insert<I>(data, i, kFastSearchBudget); match.length >= kMinMatchLength) {
                if (end - out < 2) return Error::OutputTooSmall;
                reference(out, match.length, match.distance);
                i += match.length;
            } else if (space_pair(data, i)) {
                if (out == end) return Error::OutputTooSmall;
                *out++ = data[i + 1] ^ 128;
                i += 2;
            } else if (literal(data[i])) {
                if (out == end) return Error::OutputTooSmall;
                *out++ = data[i++];
            } else {
                i = start + raw_length<true>(data.subspan(start));
                Match tail {};
                if (i - start > kMinMatchLength) {
                    insert_range<I>(data, start + 1, i - kMinMatchLength);
                    tail = find_insert<I>(data, i - kMinMatchLength, kFastSearchBudget, kMinMatchLength);
                    insert_range<I>(data, i - 2, i);
                } else {
                    insert_range<I>(data, start + 1, i);
                }
                // Replacing a 3-byte suffix with a 2-byte reference saves one byte
                // without changing where the raw run ends.
                const auto prefix = i - start - (tail.length ? kMinMatchLength : 0);
                const auto needed = prefix + 1 + (tail.length ? 2 : 0);
                if (static_cast<std::size_t>(end - out) < needed)
                    return Error::OutputTooSmall;
                raw(out, data.subspan(start, prefix));
                if (tail.length) reference(out, kMinMatchLength, tail.distance);
                continue;
            }
            if (i > start + 1) insert_range<I>(data, std::max(start + 1, i - 2), i);
        }
        return static_cast<Result>(out - output.data());
    }

    template <Index I>
    Result balanced(const Input data, const Output output) noexcept {
        Byte *out = output.data();
        const Byte *const end = out + output.size();
        std::size_t i = 0;
        while (i < data.size()) {
            const auto start = i;
            if (const auto match = find_insert<I, true>(data, i, kSearchBudget); match.length >= kMinMatchLength) {
                if (end - out < 2) return Error::OutputTooSmall;
                reference(out, match.length, match.distance);
                i += match.length;
            } else if (space_pair(data, i)) {
                if (out == end) return Error::OutputTooSmall;
                *out++ = data[i + 1] ^ 128;
                i += 2;
            } else if (literal(data[i])) {
                if (out == end) return Error::OutputTooSmall;
                *out++ = data[i++];
            } else {
                i = start + raw_length(data.subspan(start));
                const auto length = static_cast<unsigned>(i - start);
                unsigned best_cost = length + 1, split = 0;
                Match best {};
                // Search inside this raw run, limiting matches to its end so that
                // splitting the run leaves subsequent tokenization unchanged.
                for (auto pos = start + 1; pos < i; ++pos) {
                    const auto prefix = static_cast<unsigned>(pos - start), remaining = static_cast<unsigned>(i - pos);
                    if (remaining >= kMinMatchLength) {
                        const auto m = find_insert<I, true>(data, pos, kSearchBudget, remaining);
                        if (m.length >= kMinMatchLength) {
                            const unsigned suffix = remaining - m.length;
                            if (const unsigned cost = prefix + 1 + 2 + (suffix ? suffix + 1 : 0); cost < best_cost) {
                                best_cost = cost;
                                best = m;
                                split = prefix;
                            }
                        }
                    } else {
                        insert<I>(data, pos);
                    }
                }
                if (static_cast<std::size_t>(end - out) < best_cost)
                    return Error::OutputTooSmall;
                if (best.length >= kMinMatchLength) {
                    raw(out, data.subspan(start, split));
                    reference(out, best.length, best.distance);
                    if (const auto suffix = length - split - best.length) {
                        raw(out, data.subspan(i - suffix, suffix));
                    }
                } else {
                    raw(out, data.subspan(start, length));
                }
                continue; // Raw-run positions were already indexed above.
            }
            for (auto pos = start + 1; pos < i; ++pos) {
                insert<I>(data, pos);
            }
        }
        return static_cast<Result>(out - output.data());
    }

    template <Index I>
    Result optimal(const Input data, const Output output) noexcept {
        const auto n = data.size();
        for (std::size_t i = 0; i < n; ++i) {
            matches_[i] = StoredMatch{find_insert<I>(data, i, kNil)};
        }
        // Only the next ten costs are needed. Mirror the ring for contiguous SIMD loads across its end.
        std::array<std::uint32_t, 2 * kCostWindow> costs {};
        // Uncomputed tail positions are invalid choices; the empty suffix has zero cost.
        costs.fill(kNil / 2);
        costs[n & (kCostWindow - 1)] = 0;
        costs[(n & (kCostWindow - 1)) + kCostWindow] = 0;
        for (std::size_t i = n; i-- > 0;) {
            const auto slot = i & (kCostWindow - 1);
            const auto *cost = costs.data() + slot;
            std::uint32_t best = kNil;
            Byte choice = 0;
            const auto consider = [&](const std::uint32_t token_cost, const unsigned length,
                                      const TokenKind kind) noexcept {
                choice = token_cost < best ? encode_choice(kind, length) : choice;
                best = std::min(best, token_cost);
            };
            if (literal(data[i])) consider(1 + cost[1], 1, TokenKind::Literal);
            if (space_pair(data, i)) consider(1 + cost[2], 2, TokenKind::SpacePair);
#if defined(__ARM_NEON)
            const uint32x4_t lengths_a = {1, 2, 3, 4}, lengths_b = {5, 6, 7, 8};
            const auto a = vaddq_u32(vld1q_u32(cost + 1), lengths_a);
            const auto b = vaddq_u32(vld1q_u32(cost + 5), lengths_b);
            if (const auto raw_min = vminvq_u32(vminq_u32(a, b)); raw_min + 1 < best) {
                const auto target = vdupq_n_u32(raw_min), invalid = vdupq_n_u32(16);
                const auto lengths = vminq_u32(vbslq_u32(vceqq_u32(a, target), lengths_a, invalid),
                                               vbslq_u32(vceqq_u32(b, target), lengths_b, invalid));
                consider(raw_min + 1, vminvq_u32(lengths), TokenKind::Raw);
            }
            if (matches_[i].length() >= kMinMatchLength) {
                const uint32x4_t ref_a = {3, 4, 5, 6}, ref_b = {7, 8, 9, 10};
                const auto limit = vdupq_n_u32(matches_[i].length()), invalid = vdupq_n_u32(kNil / 2);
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
            const auto raw_limit = std::min<std::size_t>(kMaxRawLength, n - i);
            for (unsigned len = 1; len <= raw_limit; ++len) {
                consider(1 + len + cost[len], len, TokenKind::Raw);
            }
            for (unsigned len = kMinMatchLength; len <= matches_[i].length(); ++len) {
                consider(2 + cost[len], len, TokenKind::Reference);
            }
#endif
            costs[slot] = best;
            costs[slot + kCostWindow] = best;
            choices_[i] = choice;
        }
        if (costs[0] > output.size()) return Error::OutputTooSmall;
        Byte *out = output.data();
        for (std::size_t i = 0; i < n;) {
            const auto choice = choices_[i];
            const auto len = choice_length(choice);
            switch (choice_kind(choice)) {
                case TokenKind::Literal:
                    *out++ = data[i];
                    break;
                case TokenKind::SpacePair:
                    *out++ = data[i + 1] ^ 128;
                    break;
                case TokenKind::Raw:
                    raw(out, data.subspan(i, len));
                    break;
                case TokenKind::Reference:
                    reference(out, len, matches_[i].distance());
                    break;
            }
            i += len;
        }
        return static_cast<Result>(out - output.data());
    }

    template <Index I>
    Result compress_level(const Input data, const Output output, const Level level) noexcept {
        if (level == Level::Fast) {
            return fast<I>(data, output);
        }
        if (level == Level::Balanced) {
            return balanced<I>(data, output);
        }
        return optimal<I>(data, output);
    }

public:
    /// Input/output are borrowed and must not overlap. Twice the input size is a safe output bound;
    /// smaller buffers succeed if the encoded result fits. On failure discard any partial output.
    /// Input size must not exceed (UINT32_MAX / 2 - 16) / 2; allocation failure terminates the process.
    /// Each concurrent caller needs its own Compressor and output storage.
    [[nodiscard]] Result compress(const Input data, const Output output,
                                  const Level level = Level::Best, const Index index = Index::Chain) noexcept {
        if (data.empty()) return {};
        if (output.empty()) return Error::OutputTooSmall;
        prepare(data.size(), index, level);
        return index == Index::Chain ? compress_level<Index::Chain>(data, output, level)
                                     : compress_level<Index::Grouped>(data, output, level);
    }
};

// The caller ensures a valid backward distance, a length of 3..10 bytes,
// and enough output capacity for the whole reference.
inline void copy_reference(Byte *destination, const unsigned distance, const unsigned length) noexcept {
    const Byte *const source = destination - distance;
#if defined(__aarch64__) || defined(_M_ARM64)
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
    } else if (distance == 1) {
        std::memset(destination, *source, length);
    } else {
        for (unsigned j = 0; j < length; ++j) {
            destination[j] = source[j];
        }
    }
#else
    // Sequential copy supports self-referencing tokens.
    for (unsigned j = 0; j < length; ++j) {
        destination[j] = source[j];
    }
#endif
}

} // namespace impl

using Compressor = impl::Compressor;

/// Compress using a reusable context; requirements are the same as Compressor::compress().
[[nodiscard]] inline Result compress(Compressor &ctx, const Input data, const Output output,
                                     const Level level = Level::Best, const Index index = Index::Chain) noexcept {
    return ctx.compress(data, output, level, index);
}

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(gnu::noinline) && __has_cpp_attribute(gnu::aligned)
[[gnu::noinline, gnu::aligned(64)]]
#endif
#endif
/// Input/output are borrowed and must not overlap. Output needs at least five times the input size.
/// Capacity is checked once; malformed input may leave a decoded prefix.
[[nodiscard]] inline Result decompress(const Input data, const Output output) noexcept {
    if (data.size() > output.size() / 5) return Error::OutputTooSmall;
    Byte *const out = output.data();
    std::size_t i = 0;
    std::size_t written = 0;
    while (i < data.size()) {
        if (const Byte c = data[i++]; c >= 1 && c <= impl::kMaxRawLength) {
            if (data.size() - i < c) return Error::InvalidInput;
            std::memcpy(out + written, data.data() + i, c);
            written += c;
            i += c;
        } else if (c < 128) {
            out[written++] = c;
        } else if (c >= 192) {
            out[written++] = 32;
            out[written++] = c ^ 128;
        } else {
            if (i == data.size()) return Error::InvalidInput;
            const unsigned code = ((static_cast<unsigned>(c) << 8) | data[i++]) & 0x3fff;
            const unsigned distance = code >> impl::kLengthBits;
            const unsigned length = (code & 0x07) + impl::kMinMatchLength;
            if (distance == 0 || distance > written) return Error::InvalidInput;
            impl::copy_reference(out + written, distance, length);
            written += length;
        }
    }
    return written;
}

} // namespace palmdoc
