use crate::Error;
use std::{mem::MaybeUninit, slice};

/// Output storage for the codec.
///
/// Implemented for `Vec<u8>`, `[u8]` and `[MaybeUninit<u8>]`. Pass arrays as
/// slices (`&mut array[..]`). Operations overwrite rather than append:
/// - Vec grows as needed, retains its allocation, and is empty on codec errors.
/// - Slices never grow. Only the returned prefix is output; discard it on error.
///
/// Writes do not pre-zero storage. [`crate::compress_into`] leaves output
/// unchanged if context creation fails before preparation.
///
/// # Safety
/// `prepare` must keep the returned storage valid until `finish` or the next
/// preparation, with exclusive writable access throughout the operation.
/// `finish` must expose exactly the first `written` bytes of that same storage
/// and keep them valid for the returned borrow. A failed operation may skip
/// `finish`; the buffer must remain valid even after partial writes.
/// Preparing initialized storage must preserve its initialization.
pub unsafe trait Buffer {
    /// Prepare storage, growing it if supported. The suggested capacity is a
    /// bound, not a requirement for fixed buffers; the codec checks capacity.
    ///
    /// # Safety
    /// The caller must preserve initialization of previously initialized bytes,
    /// including on failure, and must not deinitialize them through this view.
    unsafe fn prepare(
        &mut self,
        suggested_capacity: usize,
    ) -> Result<&mut [MaybeUninit<u8>], Error>;

    /// Publish the initialized prefix after a successful write.
    ///
    /// # Safety
    /// Must follow a successful `prepare`, with no intervening storage changes.
    /// `written` must fit that storage and every byte in the prefix must have
    /// been initialized. Call at most once per preparation.
    unsafe fn finish(&mut self, written: usize) -> &[u8];
}

// SAFETY: Vec keeps its allocation stable between preparation and completion.
// Clearing its length keeps partially written output inaccessible on failure.
unsafe impl Buffer for Vec<u8> {
    #[inline]
    unsafe fn prepare(
        &mut self,
        suggested_capacity: usize,
    ) -> Result<&mut [MaybeUninit<u8>], Error> {
        self.clear();
        if self.capacity() < suggested_capacity {
            self.try_reserve_exact(suggested_capacity)
                .map_err(|_| Error::AllocationFailed)?;
        }
        Ok(self.spare_capacity_mut())
    }

    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        // SAFETY: the caller guarantees an initialized prefix within capacity.
        unsafe { self.set_len(written) };
        self.as_slice()
    }
}

// SAFETY: the slice has stable storage, and prepare's caller must preserve its
// initialization even if the codec fails after writing only part of the output.
unsafe impl Buffer for [u8] {
    #[inline]
    unsafe fn prepare(&mut self, _: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        // SAFETY: MaybeUninit<u8> has the same layout; exclusive access is held.
        Ok(unsafe { slice::from_raw_parts_mut(self.as_mut_ptr().cast(), self.len()) })
    }

    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        &self[..written]
    }
}

// SAFETY: storage is stable and finish exposes only the caller-proven prefix.
unsafe impl Buffer for [MaybeUninit<u8>] {
    #[inline]
    unsafe fn prepare(&mut self, _: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        Ok(self)
    }

    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        // SAFETY: the caller guarantees the prefix is initialized and in bounds.
        unsafe { slice::from_raw_parts(self.as_ptr().cast(), written) }
    }
}
