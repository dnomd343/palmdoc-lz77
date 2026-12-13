use crate::{ffi, Buffer, Error};
use std::ptr::NonNull;

// Results below the reserved error range are byte counts.
fn result_size(result: u64) -> Result<usize, Error> {
    match result {
        size if size < ffi::PDLZ77_ERROR_MIN => usize::try_from(size).map_err(|_| Error::UnexpectedFailure),
        ffi::PDLZ77_OUTPUT_TOO_SMALL => Err(Error::OutputTooSmall),
        ffi::PDLZ77_TRUNCATED_LITERAL_RUN => Err(Error::TruncatedLiteralRun),
        ffi::PDLZ77_TRUNCATED_REFERENCE => Err(Error::TruncatedReference),
        ffi::PDLZ77_INVALID_DISTANCE => Err(Error::InvalidDistance),
        ffi::PDLZ77_INPUT_TOO_LARGE => Err(Error::InputTooLarge),
        ffi::PDLZ77_ALLOCATION_FAILED => Err(Error::AllocationFailed),
        _ => Err(Error::UnexpectedFailure),
    }
}

/// Returns the initialized prefix on success.
///
/// # Safety
///
/// Call after successful preparation and before `finish`, with the same
/// storage and its prepared slice length as `capacity`. If `result` is a
/// byte count within that capacity, the entire prefix must be initialized.
unsafe fn finish_output<B: Buffer + ?Sized>(output: &mut B, result: u64, capacity: usize) -> Result<&[u8], Error> {
    let written = result_size(result)?;
    if written > capacity {
        return Err(Error::UnexpectedFailure);
    }
    // SAFETY: The caller provides initialized output and the count fits.
    Ok(unsafe { output.finish(written) })
}

/// Compression presets for different speed and size trade-offs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Level {
    /// Bounded search with greedy tokens and a raw-run suffix probe.
    Fast,
    /// Greedy compression with a higher search limit and match probes within
    /// raw runs.
    Balanced,
    /// Full match search and dynamic programming for minimum encoded size.
    Best,
}

// Upper bound on the compressed size in bytes.
fn compression_bound(size: usize, level: Level) -> Result<usize, Error> {
    let (limit, divisor) = match level {
        Level::Fast | Level::Balanced => (u32::MAX as usize, 2),
        Level::Best => ((u32::MAX / 4 - 8) as usize, 8),
    };
    if size > limit.min(isize::MAX as usize) {
        return Err(Error::InputTooLarge);
    }

    let bound = size + size.div_ceil(divisor);
    if bound > isize::MAX as usize {
        return Err(Error::InputTooLarge);
    }
    Ok(bound)
}

// Upper bound on the decompressed size in bytes.
fn decompression_bound(size: usize) -> Result<usize, Error> {
    if size > isize::MAX as usize / 5 {
        return Err(Error::InputTooLarge);
    }
    Ok(size * 5)
}

struct Context<T>(Option<NonNull<T>>);

impl<T> Context<T> {
    fn new() -> Self {
        Self(None)
    }

    /// Compresses with exclusive use of a context, creating it on first use.
    ///
    /// # Safety
    ///
    /// The FFI functions must match this context. The input length must be
    /// within the compressor's limit, and `bound` must cover its output.
    #[inline]
    unsafe fn compress<'a, B: Buffer + ?Sized>(
        &mut self,
        data: &[u8],
        output: &'a mut B,
        bound: usize,
        create: unsafe extern "C" fn() -> *mut T,
        checked: unsafe extern "C" fn(*mut T, *const u8, usize, *mut u8, usize) -> u64,
        unchecked: unsafe extern "C" fn(*mut T, *const u8, usize, *mut u8) -> u64,
    ) -> Result<&'a [u8], Error> {
        let context = if let Some(context) = self.0 {
            context
        } else {
            // SAFETY: The constructor returns an owned context or null.
            let context = NonNull::new(unsafe { create() }).ok_or(Error::AllocationFailed)?;
            self.0 = Some(context);
            context
        };

        // SAFETY: The buffers are disjoint and valid for the call. The checked
        // entry receives the actual capacity, and the unchecked entry is used
        // only when the output bound fits. Success implies an initialized
        // prefix of the reported length.
        unsafe {
            let storage = output.prepare(bound)?;
            let capacity = storage.len();
            let destination = storage.as_mut_ptr().cast();
            let result = if capacity >= bound {
                unchecked(context.as_ptr(), data.as_ptr(), data.len(), destination)
            } else {
                checked(context.as_ptr(), data.as_ptr(), data.len(), destination, capacity)
            };
            finish_output(output, result, capacity)
        }
    }

    fn destroy(&mut self, destroy: unsafe extern "C" fn(*const T)) {
        if let Some(context) = self.0.take() {
            // SAFETY: The matching destructor releases this owned context.
            unsafe { destroy(context.as_ptr()) };
        }
    }
}

/// Reusable compressor for independent records.
///
/// Each level allocates workspace on first use and reuses it across calls.
/// The compressor can move between threads and requires exclusive access
/// during compression.
pub struct Compressor {
    fast: Context<ffi::pdlz77_fast_ctx>,
    balanced: Context<ffi::pdlz77_balanced_ctx>,
    best: Context<ffi::pdlz77_best_ctx>,
}

// SAFETY: The contexts are exclusively owned and have no thread affinity.
// Compression requires a mutable borrow of the compressor.
unsafe impl Send for Compressor {}

impl Default for Compressor {
    fn default() -> Self {
        Self::new()
    }
}

impl Compressor {
    /// Creates a compressor that allocates workspace on first use.
    pub fn new() -> Self {
        Self {
            fast: Context::new(),
            balanced: Context::new(),
            best: Context::new(),
        }
    }

    /// Compresses one record into `output` and returns its initialized prefix.
    ///
    /// For an input of length `n`, a fixed buffer of `n + ceil(n / 2)` bytes
    /// suffices for Fast and Balanced, and `n + ceil(n / 8)` for Best.
    /// Smaller buffers work if the result fits. See [`Buffer`] for output state
    /// on error. If context creation fails, output is unchanged.
    #[inline]
    pub fn compress<'a, B: Buffer + ?Sized>(
        &mut self,
        data: &[u8],
        output: &'a mut B,
        level: Level,
    ) -> Result<&'a [u8], Error> {
        let bound = compression_bound(data.len(), level);
        if data.is_empty() || bound.is_err() {
            // SAFETY: The empty prefix is valid after successful preparation.
            unsafe {
                output.prepare(0)?;
                bound?;
                return Ok(output.finish(0));
            }
        }

        let bound = bound?;

        // SAFETY: Each arm uses the matching context and functions. The input
        // length and output bound were checked for that level.
        unsafe {
            match level {
                Level::Fast => self.fast.compress(
                    data,
                    output,
                    bound,
                    ffi::pdlz77_fast_ctx_create,
                    ffi::pdlz77_compress_fast,
                    ffi::pdlz77_compress_fast_unsafe,
                ),
                Level::Balanced => self.balanced.compress(
                    data,
                    output,
                    bound,
                    ffi::pdlz77_balanced_ctx_create,
                    ffi::pdlz77_compress_balanced,
                    ffi::pdlz77_compress_balanced_unsafe,
                ),
                Level::Best => self.best.compress(
                    data,
                    output,
                    bound,
                    ffi::pdlz77_best_ctx_create,
                    ffi::pdlz77_compress_best,
                    ffi::pdlz77_compress_best_unsafe,
                ),
            }
        }
    }
}

impl Drop for Compressor {
    fn drop(&mut self) {
        self.fast.destroy(ffi::pdlz77_fast_ctx_destroy);
        self.balanced.destroy(ffi::pdlz77_balanced_ctx_destroy);
        self.best.destroy(ffi::pdlz77_best_ctx_destroy);
    }
}

/// Compresses one record into a new vector using a temporary context.
#[inline]
pub fn compress(data: &[u8], level: Level) -> Result<Vec<u8>, Error> {
    let mut output = Vec::new();
    compress_into(data, &mut output, level)?;
    Ok(output)
}

/// Compresses into caller-provided storage using a temporary context.
///
/// See [`Compressor::compress`] for buffer requirements. Output is unchanged
/// if context creation fails.
#[inline]
pub fn compress_into<'a, B: Buffer + ?Sized>(data: &[u8], output: &'a mut B, level: Level) -> Result<&'a [u8], Error> {
    Compressor::new().compress(data, output, level)
}

/// Decompresses one PalmDOC record into a new vector.
pub fn decompress(data: &[u8]) -> Result<Vec<u8>, Error> {
    let mut output = Vec::new();
    decompress_into(data, &mut output)?;
    Ok(output)
}

/// Decompresses one record into `output` and returns its initialized prefix.
///
/// The output bound is `5 * data.len()`. Smaller buffers use checked
/// decompression, which may need up to nine bytes past the decoded size.
/// An exact-size buffer can return [`Error::OutputTooSmall`]. See [`Buffer`]
/// for output state on error.
pub fn decompress_into<'a, B: Buffer + ?Sized>(data: &[u8], output: &'a mut B) -> Result<&'a [u8], Error> {
    let bound = decompression_bound(data.len());
    // SAFETY: The prepared storage is disjoint from the input. The checked
    // entry receives the actual capacity, and the unchecked entry is used
    // only when the output bound fits. Success implies an initialized prefix
    // of the reported length.
    unsafe {
        let storage = output.prepare(bound.unwrap_or(0))?;
        let bound = bound?;
        let capacity = storage.len();
        let destination = storage.as_mut_ptr().cast();
        let result = if capacity >= bound {
            ffi::pdlz77_decompress_unsafe(data.as_ptr(), data.len(), destination)
        } else {
            ffi::pdlz77_decompress(data.as_ptr(), data.len(), destination, capacity)
        };
        finish_output(output, result, capacity)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checks_result_code_boundary() {
        assert_eq!(result_size(0), Ok(0));
        let max_count = (ffi::PDLZ77_ERROR_MIN - 1).min(usize::MAX as u64);
        assert_eq!(result_size(max_count), Ok(max_count as usize));
        assert_eq!(result_size(ffi::PDLZ77_ERROR_MIN), Err(Error::UnexpectedFailure));
    }

    #[test]
    fn maps_known_error_codes() {
        for (code, error) in [
            (ffi::PDLZ77_ALLOCATION_FAILED, Error::AllocationFailed),
            (ffi::PDLZ77_INPUT_TOO_LARGE, Error::InputTooLarge),
            (ffi::PDLZ77_OUTPUT_TOO_SMALL, Error::OutputTooSmall),
            (ffi::PDLZ77_TRUNCATED_LITERAL_RUN, Error::TruncatedLiteralRun),
            (ffi::PDLZ77_TRUNCATED_REFERENCE, Error::TruncatedReference),
            (ffi::PDLZ77_INVALID_DISTANCE, Error::InvalidDistance),
        ] {
            assert_eq!(result_size(code), Err(error), "code {code:#018x}");
        }
    }

    #[test]
    fn checks_compression_limits() {
        let fast_limit = ((isize::MAX as u64 * 2 / 3).min(u64::from(u32::MAX))) as usize;
        let best_limit = (u32::MAX / 4 - 8) as usize;
        for (level, limit, divisor) in [
            (Level::Fast, fast_limit, 2),
            (Level::Balanced, fast_limit, 2),
            (Level::Best, best_limit, 8),
        ] {
            assert_eq!(compression_bound(limit, level), Ok(limit + limit.div_ceil(divisor)));
            assert_eq!(compression_bound(limit + 1, level), Err(Error::InputTooLarge));
        }
        for level in [Level::Fast, Level::Balanced, Level::Best] {
            assert_eq!(compression_bound(usize::MAX, level), Err(Error::InputTooLarge));
        }
    }

    #[test]
    fn checks_decompression_limit() {
        let max_decode = isize::MAX as usize / 5;
        assert_eq!(decompression_bound(max_decode), Ok(max_decode * 5));
        assert_eq!(decompression_bound(max_decode + 1), Err(Error::InputTooLarge));
    }

    #[test]
    fn context_failure_keeps_output() {
        extern "C" fn create_null() -> *mut ffi::pdlz77_fast_ctx {
            std::ptr::null_mut()
        }

        let mut context = Context::new();
        let mut output = b"old output".to_vec();
        let input = b"input";
        let bound = compression_bound(input.len(), Level::Fast).unwrap();
        // SAFETY: The constructor simulates a failed allocation. The other
        // functions and the output bound are for the matching Fast context.
        let result = unsafe {
            context.compress(
                input,
                &mut output,
                bound,
                create_null,
                ffi::pdlz77_compress_fast,
                ffi::pdlz77_compress_fast_unsafe,
            )
        };
        assert_eq!(result, Err(Error::AllocationFailed));
        assert_eq!(output, b"old output");
        assert!(context.0.is_none());
    }

    #[test]
    fn rejects_excess_output_counts() {
        let mut output = [0xa5; 8];
        let capacity = output.len();
        for count in [capacity as u64 + 1, 1_u64 << 32] {
            // SAFETY: Preparation succeeds, and the simulated counts are
            // rejected before any prefix is exposed.
            assert_eq!(
                unsafe {
                    output[..].prepare(0).unwrap();
                    finish_output(&mut output[..], count, capacity)
                },
                Err(Error::UnexpectedFailure)
            );
            assert_eq!(output, [0xa5; 8]);
        }
    }
}
