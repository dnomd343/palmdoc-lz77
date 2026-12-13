use crate::Error;
use std::{mem::MaybeUninit, slice};

/// Output storage for the codec.
///
/// The codec obtains writable storage with [`prepare`](Self::prepare) and
/// returns the initialized prefix with [`finish`](Self::finish) on success.
///
/// # Built-in implementations
///
/// Output starts at index zero. Pass arrays as slices (`&mut array[..]`).
///
/// - `Vec<u8>` clears its length during preparation and grows as needed. If
///   preparation or the codec fails after that, its length remains zero.
/// - `[u8]` and `[MaybeUninit<u8>]` have a fixed length. On error, the codec
///   may have overwritten part of the slice.
///
/// # Safety
///
/// Implementations must keep the prepared storage valid while the codec
/// writes and through any matching `finish` call.
///
/// - Grant exclusive write access in `prepare`. The range must be disjoint
///   from the codec input, and initialized bytes must stay initialized.
/// - Return the first `written` bytes of the same storage from `finish` and
///   keep those bytes valid for the lifetime of the returned slice.
/// - The buffer must remain safe to reuse or drop if `prepare` fails or if
///   `finish` is skipped, even if the codec writes only part of the output.
pub unsafe trait Buffer {
    /// Returns a writable slice for the codec's output.
    ///
    /// When the codec writes, `capacity_hint` is an upper bound on output size.
    /// The returned slice may be shorter. Its length is the writable capacity.
    ///
    /// # Errors
    ///
    /// Returns an error if preparation fails, for example when the buffer
    /// cannot allocate the storage it needs.
    ///
    /// # Safety
    ///
    /// Keep previously initialized bytes initialized even if writing fails.
    /// For `[u8]` backing storage, this applies to the entire slice.
    unsafe fn prepare(&mut self, capacity_hint: usize) -> Result<&mut [MaybeUninit<u8>], Error>;

    /// Borrows the first `written` bytes of the prepared buffer as a slice.
    ///
    /// # Safety
    ///
    /// - Call only if the most recent [`prepare`](Self::prepare) succeeded,
    ///   and at most once for that preparation.
    /// - Keep the prepared storage unchanged except for writing the output.
    /// - `written` must be at most the prepared slice's length, and the first
    ///   `written` bytes must all be initialized.
    unsafe fn finish(&mut self, written: usize) -> &[u8];
}

// SAFETY: The vector lends its spare capacity after clearing its length.
// Its allocation stays stable, and it remains valid if `finish` is skipped.
unsafe impl Buffer for Vec<u8> {
    /// Clears the vector and reserves capacity if needed.
    ///
    /// # Errors
    ///
    /// Returns [`Error::AllocationFailed`] if capacity reservation fails.
    #[inline]
    unsafe fn prepare(&mut self, capacity_hint: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        self.clear();
        if self.capacity() < capacity_hint {
            self.try_reserve_exact(capacity_hint)
                .map_err(|_| Error::AllocationFailed)?;
        }
        Ok(self.spare_capacity_mut())
    }

    /// Sets the vector's length to `written` and returns a slice of its contents.
    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        // SAFETY: The caller guarantees that `written` fits the spare
        // capacity and that the first `written` bytes are initialized.
        unsafe { self.set_len(written) };
        self.as_slice()
    }
}

// SAFETY: Both methods borrow the same slice. The caller keeps its bytes
// initialized even if writing fails partway through.
unsafe impl Buffer for [u8] {
    #[inline]
    unsafe fn prepare(&mut self, _: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        // SAFETY: Both element types have the same layout. The mutable
        // borrow of `self` provides exclusive access to the entire range.
        Ok(unsafe { slice::from_raw_parts_mut(self.as_mut_ptr().cast(), self.len()) })
    }

    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        &self[..written]
    }
}

// SAFETY: Both methods borrow the same storage. `finish` exposes only the
// initialized prefix. The slice stays valid if `finish` is skipped.
unsafe impl Buffer for [MaybeUninit<u8>] {
    #[inline]
    unsafe fn prepare(&mut self, _: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        Ok(self)
    }

    #[inline]
    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        // SAFETY: Both element types have the same layout. The caller
        // guarantees that the prefix is within the slice and initialized.
        unsafe { slice::from_raw_parts(self.as_ptr().cast(), written) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vec_grows_and_sets_len() {
        let mut output = b"old".to_vec();
        let hint = output.capacity() + 1;
        // SAFETY: Only initialized byte values are written into the storage.
        let storage = unsafe { output.prepare(hint) }.unwrap();
        assert!(storage.len() >= hint);
        storage[0].write(b'n');
        storage[1].write(b'o');

        // SAFETY: The first two bytes of the prepared storage are initialized.
        assert_eq!(unsafe { output.finish(2) }, b"no");
        assert_eq!(output, b"no");
    }

    #[test]
    fn vec_clears_on_reserve_failure() {
        let mut output = b"old output".to_vec();
        let allocation = (output.as_ptr(), output.capacity());
        // SAFETY: The requested capacity cannot fit and no storage is written.
        let error = unsafe { output.prepare(usize::MAX) }.unwrap_err();
        assert_eq!(error, Error::AllocationFailed);
        assert!(output.is_empty());
        assert_eq!((output.as_ptr(), output.capacity()), allocation);
    }

    #[test]
    fn byte_slice_preserves_tail() {
        let mut output = *b"old";
        // SAFETY: Writing an initialized byte preserves slice validity.
        let storage = unsafe { output[..].prepare(8) }.unwrap();
        assert_eq!(storage.len(), 3);
        storage[0].write(b'n');

        // SAFETY: The first byte is initialized and within the prepared range.
        assert_eq!(unsafe { output[..].finish(1) }, b"n");
        assert_eq!(&output, b"nld");
    }

    #[test]
    fn uninit_slice_exposes_prefix() {
        let mut output = [MaybeUninit::uninit(); 3];
        // SAFETY: Only initialized byte values are written into the storage.
        let storage = unsafe { output[..].prepare(8) }.unwrap();
        assert_eq!(storage.len(), 3);
        storage[0].write(b'a');
        storage[1].write(b'b');

        // SAFETY: The first two bytes are initialized, and the third is omitted.
        assert_eq!(unsafe { output[..].finish(2) }, b"ab");
    }
}
