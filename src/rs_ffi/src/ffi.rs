//! Bindings to the public C API in palmdoc_lz77/include/palmdoc_lz77.h.

use std::ffi::c_void;

pub(super) const ERROR_OUTPUT_TOO_SMALL: u64 = u64::MAX;
pub(super) const ERROR_MIN: u64 = u64::MAX - 255;
pub(super) const ERROR_INVALID_INPUT: u64 = u64::MAX - 1;
pub(super) const ERROR_INPUT_TOO_LARGE: u64 = u64::MAX - 3;

extern "C" {
    pub(super) fn palmdoc_cctx_create() -> *mut c_void;
    pub(super) fn palmdoc_cctx_destroy(context: *mut c_void);
    pub(super) fn palmdoc_compress_bound(size: usize) -> u64;
    pub(super) fn palmdoc_decompress_bound(size: usize) -> u64;
    pub(super) fn palmdoc_compress_fast(
        context: *mut c_void,
        input: *const c_void,
        size: usize,
        output: *mut c_void,
        capacity: usize,
    ) -> u64;
    pub(super) fn palmdoc_compress_balanced(
        context: *mut c_void,
        input: *const c_void,
        size: usize,
        output: *mut c_void,
        capacity: usize,
    ) -> u64;
    pub(super) fn palmdoc_compress_best(
        context: *mut c_void,
        input: *const c_void,
        size: usize,
        output: *mut c_void,
        capacity: usize,
    ) -> u64;
    pub(super) fn palmdoc_decompress(
        input: *const c_void,
        size: usize,
        output: *mut c_void,
        capacity: usize,
    ) -> u64;
}
