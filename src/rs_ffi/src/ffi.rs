//! Bindings to the private codec ABI in src/ffi/palmdoc_lz77_ffi.h.

pub(super) const PDLZ77_ALLOCATION_FAILED: u64 = u64::MAX - 0x00;
pub(super) const PDLZ77_INPUT_TOO_LARGE: u64 = u64::MAX - 0x01;
pub(super) const PDLZ77_OUTPUT_TOO_SMALL: u64 = u64::MAX - 0x02;
pub(super) const PDLZ77_TRUNCATED_LITERAL_RUN: u64 = u64::MAX - 0x10;
pub(super) const PDLZ77_TRUNCATED_REFERENCE: u64 = u64::MAX - 0x11;
pub(super) const PDLZ77_INVALID_DISTANCE: u64 = u64::MAX - 0x12;
pub(super) const PDLZ77_ERROR_MIN: u64 = u64::MAX - 0xff;

#[rustfmt::skip]
macro_rules! compression_bindings {
    ($context:ident, $create:ident, $destroy:ident, $checked:ident, $unchecked:ident) => {
        #[allow(non_camel_case_types)]
        #[repr(C)]
        pub(super) struct $context {
            _opaque: [u8; 0],
        }

        extern "C" {
            pub(super) fn $create() -> *mut $context;
            pub(super) fn $destroy(context: *const $context);
            pub(super) fn $checked(
                context: *mut $context,
                input: *const u8,
                size: usize,
                output: *mut u8,
                capacity: usize,
            ) -> u64;
            pub(super) fn $unchecked(
                context: *mut $context,
                input: *const u8,
                size: usize,
                output: *mut u8,
            ) -> u64;
        }
    };
}

compression_bindings!(
    pdlz77_fast_ctx,
    pdlz77_fast_ctx_create,
    pdlz77_fast_ctx_destroy,
    pdlz77_compress_fast,
    pdlz77_compress_fast_unsafe
);
compression_bindings!(
    pdlz77_balanced_ctx,
    pdlz77_balanced_ctx_create,
    pdlz77_balanced_ctx_destroy,
    pdlz77_compress_balanced,
    pdlz77_compress_balanced_unsafe
);
compression_bindings!(
    pdlz77_best_ctx,
    pdlz77_best_ctx_create,
    pdlz77_best_ctx_destroy,
    pdlz77_compress_best,
    pdlz77_compress_best_unsafe
);

#[rustfmt::skip]
extern "C" {
    pub(super) fn pdlz77_decompress(
        input: *const u8,
        size: usize,
        output: *mut u8,
        capacity: usize,
    ) -> u64;
    pub(super) fn pdlz77_decompress_unsafe(
        input: *const u8,
        size: usize,
        output: *mut u8,
    ) -> u64;
}
