#include <palmdoc_lz77.h>

#include "unity.h"

typedef palmdoc_result (*compress_fn)(palmdoc_cctx *, const void *, size_t, void *, size_t);
static const compress_fn compressors[] = {palmdoc_compress_fast, palmdoc_compress_balanced, palmdoc_compress_best};
static palmdoc_cctx *ctx;

void setUp(void) {
    ctx = palmdoc_cctx_create();
    TEST_ASSERT_NOT_NULL(ctx);
}

void tearDown(void) {
    palmdoc_cctx_destroy(ctx);
    ctx = NULL;
}

static void test_capacity_bounds(void) {
    /* Current compression limit; query it without allocating a large buffer. */
    const size_t max_input = 1073741815;
    TEST_ASSERT_TRUE(palmdoc_compress_bound(0) == 0);
    TEST_ASSERT_TRUE(palmdoc_decompress_bound(0) == 0);
    TEST_ASSERT_TRUE(palmdoc_compress_bound(4096) == 8192);
    TEST_ASSERT_TRUE(palmdoc_decompress_bound(4096) == 20480);
    TEST_ASSERT_TRUE(palmdoc_compress_bound(max_input) == (uint64_t)max_input * 2);
    TEST_ASSERT_TRUE(palmdoc_compress_bound((size_t)max_input + 1) == PALMDOC_ERROR_INPUT_TOO_LARGE);
    TEST_ASSERT_TRUE(palmdoc_compress_bound(SIZE_MAX) == PALMDOC_ERROR_INPUT_TOO_LARGE);
    TEST_ASSERT_TRUE(palmdoc_decompress_bound(SIZE_MAX) == PALMDOC_ERROR_INPUT_TOO_LARGE);
    TEST_ASSERT_TRUE(palmdoc_decompress_bound((size_t)PTRDIFF_MAX / 5) == (uint64_t)(PTRDIFF_MAX / 5) * 5);
    TEST_ASSERT_TRUE(palmdoc_decompress_bound((size_t)PTRDIFF_MAX / 5 + 1) == PALMDOC_ERROR_INPUT_TOO_LARGE);
    TEST_ASSERT_TRUE(!palmdoc_is_error(0));
    TEST_ASSERT_TRUE(!palmdoc_is_error(PALMDOC_ERROR_MIN - 1));
    TEST_ASSERT_TRUE(palmdoc_is_error(PALMDOC_ERROR_MIN));
    TEST_ASSERT_TRUE(palmdoc_is_error(PALMDOC_ERROR_OUTPUT_TOO_SMALL));
    TEST_ASSERT_EQUAL_STRING("No error", palmdoc_error_name(0));
    TEST_ASSERT_EQUAL_STRING("Unknown error", palmdoc_error_name(PALMDOC_ERROR_MIN));
    TEST_ASSERT_EQUAL_STRING("Malformed PalmDOC data", palmdoc_error_name(PALMDOC_ERROR_INVALID_INPUT));
}

static void test_arguments_and_empty_input(void) {
    unsigned char input = 'a', output[16];
    palmdoc_cctx_destroy(NULL);
    TEST_ASSERT_TRUE(palmdoc_compress_best(ctx, NULL, 0, NULL, 0) == 0);
    TEST_ASSERT_TRUE(palmdoc_decompress(NULL, 0, NULL, 0) == 0);
    TEST_ASSERT_TRUE(palmdoc_compress_best(NULL, NULL, 0, NULL, 0) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_compress_fast(ctx, NULL, 1, output, sizeof output) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_compress_fast(ctx, &input, 1, NULL, 1) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_decompress(NULL, 1, output, sizeof output) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_decompress(&input, 1, NULL, 1) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_compress_fast(ctx, &input, 1, NULL, 0) == PALMDOC_ERROR_OUTPUT_TOO_SMALL);
    TEST_ASSERT_TRUE(palmdoc_decompress(&input, 1, NULL, 0) == PALMDOC_ERROR_OUTPUT_TOO_SMALL);
    /* Rejected scalar arguments must be checked without touching the buffers. */
    TEST_ASSERT_TRUE(palmdoc_compress_fast(ctx, &input, 1, output, SIZE_MAX) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_decompress(&input, 1, output, SIZE_MAX) == PALMDOC_ERROR_INVALID_ARGUMENT);
    TEST_ASSERT_TRUE(palmdoc_compress_fast(ctx, &input, SIZE_MAX, output, sizeof output) ==
                     PALMDOC_ERROR_INPUT_TOO_LARGE);
    TEST_ASSERT_TRUE(palmdoc_decompress(&input, SIZE_MAX, output, sizeof output) == PALMDOC_ERROR_INPUT_TOO_LARGE);
}

static void test_decode_tokens_and_malformed_input(void) {
    const unsigned char packed[] = {'a', 0x80, 0x08, 0xe2};
    const unsigned char raw[] = {3, 0, 0x80, 0xff};
    const unsigned char bad[][4] = {{3, 1, 2}, {0x80}, {0x80, 0}, {'a', 0x80, 0x10}};
    const size_t sizes[] = {3, 1, 2, 3};
    unsigned char output[20];
    size_t i;
    TEST_ASSERT_TRUE(palmdoc_decompress(packed, sizeof packed, output, sizeof output) == 6);
    TEST_ASSERT_EQUAL_MEMORY("aaaa b", output, 6);
    TEST_ASSERT_TRUE(palmdoc_decompress(raw, sizeof raw, output, sizeof output) == 3);
    TEST_ASSERT_EQUAL_MEMORY(raw + 1, output, 3);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i)
        TEST_ASSERT_TRUE(palmdoc_decompress(bad[i], sizes[i], output, sizeof output) == PALMDOC_ERROR_INVALID_INPUT);
    /* Capacity is the conservative bound, not the actual output size. */
    TEST_ASSERT_TRUE(palmdoc_decompress(packed, sizeof packed, output, 6) == PALMDOC_ERROR_OUTPUT_TOO_SMALL);
}

static void test_roundtrip_and_capacity(void) {
    unsigned char input[4096], packed[8192 + 1], decoded[40960 + 1];
    const size_t sizes[] = {4096, 0, 17, 3, 4096};
    size_t i, n;
    int level, pattern;
    for (pattern = 0; pattern < 2; ++pattern) {
        for (i = 0; i < sizeof input; ++i)
            input[i] = pattern ? 'a' : (unsigned char)i;
        for (n = 0; n < sizeof sizes / sizeof sizes[0]; ++n) {
            for (level = 0; level < 3; ++level) {
                const size_t size = sizes[n];
                const size_t capacity = (size_t)palmdoc_compress_bound(size);
                palmdoc_result encoded, decoded_size;
                packed[capacity] = 0xa5;
                encoded = compressors[level](ctx, input, size, packed, capacity);
                TEST_ASSERT_TRUE(!palmdoc_is_error(encoded));
                TEST_ASSERT_TRUE(encoded <= capacity);
                TEST_ASSERT_TRUE(packed[capacity] == 0xa5);
                decoded[5 * encoded] = 0xa5;
                decoded_size = palmdoc_decompress(packed, (size_t)encoded, decoded, (size_t)(5 * encoded));
                TEST_ASSERT_TRUE(decoded_size == size);
                if (size) TEST_ASSERT_EQUAL_MEMORY(input, decoded, size);
                TEST_ASSERT_TRUE(decoded[5 * encoded] == 0xa5);
                /* Exact-sized compression output succeeds; one byte less fails.
                 * Retry proves the same context can be reused after failure. */
                if (encoded) {
                    packed[encoded - 1] = 0xa5;
                    TEST_ASSERT_TRUE(compressors[level](ctx, input, size, packed, (size_t)encoded - 1) ==
                                     PALMDOC_ERROR_OUTPUT_TOO_SMALL);
                    TEST_ASSERT_TRUE(packed[encoded - 1] == 0xa5);
                    packed[encoded] = 0xa5;
                    TEST_ASSERT_TRUE(compressors[level](ctx, input, size, packed, (size_t)encoded) == encoded);
                    TEST_ASSERT_TRUE(packed[encoded] == 0xa5);
                    TEST_ASSERT_TRUE(palmdoc_decompress(packed, (size_t)encoded, decoded, (size_t)(5 * encoded)) ==
                                     size);
                    if (size) TEST_ASSERT_EQUAL_MEMORY(input, decoded, size);
                }
            }
        }
    }
}

static void test_compression_entry_points(void) {
    unsigned char input[4096], expected[8192], actual[8193];
    int level;
    size_t i;
    for (i = 0; i < sizeof input; ++i)
        input[i] = (unsigned char)i;
    for (level = 0; level < 3; ++level) {
        compress_fn encode = compressors[level];
        palmdoc_result size = compressors[level](ctx, input, sizeof input, expected, sizeof expected);
        TEST_ASSERT_TRUE(!palmdoc_is_error(size));
        TEST_ASSERT_TRUE(encode(ctx, NULL, 0, NULL, 0) == 0);
        TEST_ASSERT_TRUE(encode(NULL, NULL, 0, NULL, 0) == PALMDOC_ERROR_INVALID_ARGUMENT);
        TEST_ASSERT_TRUE(encode(ctx, NULL, 1, actual, sizeof actual) == PALMDOC_ERROR_INVALID_ARGUMENT);
        TEST_ASSERT_TRUE(encode(ctx, input, 1, NULL, 1) == PALMDOC_ERROR_INVALID_ARGUMENT);
        TEST_ASSERT_TRUE(encode(ctx, input, 1, actual, SIZE_MAX) == PALMDOC_ERROR_INVALID_ARGUMENT);
        TEST_ASSERT_TRUE(encode(ctx, input, SIZE_MAX, actual, sizeof actual) == PALMDOC_ERROR_INPUT_TOO_LARGE);
        TEST_ASSERT_TRUE(encode(ctx, input, 1, NULL, 0) == PALMDOC_ERROR_OUTPUT_TOO_SMALL);
        actual[size - 1] = 0xa5;
        TEST_ASSERT_TRUE(encode(ctx, input, sizeof input, actual, (size_t)size - 1) == PALMDOC_ERROR_OUTPUT_TOO_SMALL);
        TEST_ASSERT_TRUE(actual[size - 1] == 0xa5);
        actual[size] = 0xa5;
        TEST_ASSERT_TRUE(encode(ctx, input, sizeof input, actual, (size_t)size) == size);
        TEST_ASSERT_TRUE(actual[size] == 0xa5);
        TEST_ASSERT_EQUAL_MEMORY(expected, actual, (size_t)size);
    }
}

static void test_encode_known_tokens(void) {
    const unsigned char input[] = {'a', 0x80};
    const unsigned char expected[] = {'a', 1, 0x80};
    unsigned char output[4];
    TEST_ASSERT_EQUAL_UINT64(3, palmdoc_compress_fast(ctx, input, sizeof input, output, sizeof output));
    TEST_ASSERT_EQUAL_MEMORY(expected, output, sizeof expected);
    TEST_ASSERT_EQUAL_UINT64(3, palmdoc_compress_balanced(ctx, input, sizeof input, output, sizeof output));
    TEST_ASSERT_EQUAL_MEMORY(expected, output, sizeof expected);
    TEST_ASSERT_EQUAL_UINT64(3, palmdoc_compress_best(ctx, input, sizeof input, output, sizeof output));
    TEST_ASSERT_EQUAL_MEMORY(expected, output, sizeof expected);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_capacity_bounds);
    RUN_TEST(test_arguments_and_empty_input);
    RUN_TEST(test_decode_tokens_and_malformed_input);
    RUN_TEST(test_encode_known_tokens);
    RUN_TEST(test_roundtrip_and_capacity);
    RUN_TEST(test_compression_entry_points);
    return UNITY_END();
}
