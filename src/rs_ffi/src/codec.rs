use crate::{ffi, Buffer, Error};
use std::{ffi::c_void, ptr::NonNull};

fn result_size(result: u64) -> Result<usize, Error> {
    if result < ffi::ERROR_MIN {
        usize::try_from(result).map_err(|_| Error::NativeFailure)
    } else if result == ffi::ERROR_OUTPUT_TOO_SMALL {
        Err(Error::OutputTooSmall)
    } else if result == ffi::ERROR_INVALID_INPUT {
        Err(Error::InvalidInput)
    } else if result == ffi::ERROR_INPUT_TOO_LARGE {
        Err(Error::InputTooLarge)
    } else {
        Err(Error::NativeFailure)
    }
}

// SAFETY: the native writer initialized the complete successful prefix in the
// last prepared storage. No storage changes occurred after preparation.
unsafe fn finish_output<B: Buffer + ?Sized>(
    output: &mut B,
    result: u64,
    capacity: usize,
) -> Result<&[u8], Error> {
    let written = result_size(result)?;
    if written > capacity {
        return Err(Error::NativeFailure);
    }
    // SAFETY: the native contract and the capacity check satisfy finish.
    Ok(unsafe { output.finish(written) })
}

/// Compression speed/size tradeoff.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Level {
    /// Favor compression speed.
    Fast,
    /// Balance compression speed and output size.
    Balanced,
    /// Favor smaller output with a more expensive search.
    Best,
}

/// Reusable workspace for independent records.
///
/// Retains allocations across calls and errors. May move between threads;
/// compression requires exclusive access.
pub struct Compressor {
    context: NonNull<c_void>,
}

// SAFETY: the C++ object contains only exclusively owned arrays/vectors, has no
// thread affinity, and every operation requires &mut self. No pointers escape.
unsafe impl Send for Compressor {}

impl Compressor {
    /// Allocate a workspace, returning [`Error::AllocationFailed`] on failure.
    pub fn new() -> Result<Self, Error> {
        // SAFETY: creation takes no arguments and returns an owned handle or null.
        let context = unsafe { ffi::palmdoc_cctx_create() };
        Ok(Self {
            context: NonNull::new(context).ok_or(Error::AllocationFailed)?,
        })
    }

    /// Compress one record into `output`, returning its initialized prefix.
    ///
    /// See [`Buffer`] for output semantics. For supported inputs, a fixed buffer
    /// of `2 * data.len()` bytes suffices; smaller buffers work if the result fits.
    #[inline]
    pub fn compress<'a, B: Buffer + ?Sized>(
        &mut self,
        data: &[u8],
        output: &'a mut B,
        level: Level,
    ) -> Result<&'a [u8], Error> {
        let encode = match level {
            Level::Fast => ffi::palmdoc_compress_fast,
            Level::Balanced => ffi::palmdoc_compress_balanced,
            Level::Best => ffi::palmdoc_compress_best,
        };
        self.compress_into(data, output, encode)
    }

    fn compress_into<'a, B: Buffer + ?Sized>(
        &mut self,
        data: &[u8],
        output: &'a mut B,
        encode: unsafe extern "C" fn(*mut c_void, *const c_void, usize, *mut c_void, usize) -> u64,
    ) -> Result<&'a [u8], Error> {
        // SAFETY: bounds queries access no memory. Prepare preserves initialized
        // bytes, and C only writes initialized bytes, including on failure.
        unsafe {
            let bound = ffi::palmdoc_compress_bound(data.len());
            // Prepare even on invalid input to reset growable output length.
            let storage = output.prepare(result_size(bound).unwrap_or(0))?;
            result_size(bound)?;
            let capacity = storage.len();
            let result = encode(
                self.context.as_ptr(),
                data.as_ptr().cast(),
                data.len(),
                storage.as_mut_ptr().cast(),
                capacity,
            );
            // Buffers are disjoint, C retains no pointers, and initializes the
            // successful prefix. The prepared allocation has not changed.
            finish_output(output, result, capacity)
        }
    }
}

impl Drop for Compressor {
    fn drop(&mut self) {
        // SAFETY: this handle is uniquely owned and destroyed exactly once.
        unsafe { ffi::palmdoc_cctx_destroy(self.context.as_ptr()) }
    }
}

/// Compress into a new Vec using a temporary workspace.
#[inline]
pub fn compress(data: &[u8], level: Level) -> Result<Vec<u8>, Error> {
    let mut output = Vec::new();
    compress_into(data, &mut output, level)?;
    Ok(output)
}

/// Compress into caller-provided storage with a temporary context.
///
/// See [`Compressor::compress`] for buffer requirements. Output is unchanged
/// if context creation fails.
#[inline]
pub fn compress_into<'a, B: Buffer + ?Sized>(
    data: &[u8],
    output: &'a mut B,
    level: Level,
) -> Result<&'a [u8], Error> {
    Compressor::new()?.compress(data, output, level)
}

/// Decode one PalmDOC record into a newly allocated Vec.
pub fn decompress(data: &[u8]) -> Result<Vec<u8>, Error> {
    let mut output = Vec::new();
    decompress_into(data, &mut output)?;
    Ok(output)
}

/// Decode one record into `output`, returning its initialized prefix.
///
/// Fixed buffers currently require `5 * data.len()` bytes, even for smaller
/// results. Vec reserves this bound automatically. See [`Buffer`] for errors.
pub fn decompress_into<'a, B: Buffer + ?Sized>(
    data: &[u8],
    output: &'a mut B,
) -> Result<&'a [u8], Error> {
    // SAFETY: bound queries access no memory. Preparation preserves initialized
    // bytes. C writes within capacity, never reads uninitialized output, retains
    // no pointers, and initializes the full successful prefix.
    unsafe {
        let bound = ffi::palmdoc_decompress_bound(data.len());
        let storage = output.prepare(result_size(bound).unwrap_or(0))?;
        result_size(bound)?;
        let capacity = storage.len();
        let result = ffi::palmdoc_decompress(
            data.as_ptr().cast(),
            data.len(),
            storage.as_mut_ptr().cast(),
            capacity,
        );
        finish_output(output, result, capacity)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scalar_result_mapping() {
        assert_eq!(result_size(0), Ok(0));
        assert_eq!(result_size(4096), Ok(4096));
        assert_eq!(result_size(u64::MAX), Err(Error::OutputTooSmall));
        assert_eq!(
            result_size(ffi::ERROR_INVALID_INPUT),
            Err(Error::InvalidInput)
        );
        assert_eq!(result_size(ffi::ERROR_MIN), Err(Error::NativeFailure));
        assert_eq!(
            result_size(ffi::ERROR_INPUT_TOO_LARGE),
            Err(Error::InputTooLarge)
        );
    }

    #[test]
    fn rejects_unrepresentable_output_bounds() {
        for size in [usize::MAX, isize::MAX as usize / 2 + 1] {
            // SAFETY: bound queries accept lengths without accessing buffers.
            for bound in unsafe {
                [
                    ffi::palmdoc_compress_bound(size),
                    ffi::palmdoc_decompress_bound(size),
                ]
            } {
                assert_eq!(result_size(bound), Err(Error::InputTooLarge));
            }
        }
    }

    #[test]
    fn rejects_native_counts_outside_the_provided_capacity() {
        let mut output = Vec::with_capacity(16);
        for count in [9, 1_u64 << 32] {
            // SAFETY: invalid counts are rejected without publishing a prefix.
            assert_eq!(
                unsafe { finish_output(&mut output, count, 8) },
                Err(Error::NativeFailure)
            );
            assert!(output.is_empty());
        }
    }
}
