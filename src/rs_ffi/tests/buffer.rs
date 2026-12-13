use palmdoc_lz77::{compress, compress_into, decompress_into, Buffer, Compressor, Error, Level};
use std::mem::MaybeUninit;

const LEVELS: [Level; 3] = [Level::Fast, Level::Balanced, Level::Best];

#[test]
fn vec_reuses_output_capacity() {
    let largest = 8192_usize;
    let mut compressor = Compressor::new();
    let mut packed = vec![0xdd; 32];
    // Reserve enough for decoding even if the largest record grows on encoding.
    let mut decoded = Vec::with_capacity(5 * (largest + largest.div_ceil(2)));
    decoded.push(0xee);
    let decoded_allocation = (decoded.as_ptr(), decoded.capacity());
    let mut packed_allocation = None;

    for size in [largest, 0, 17, 4096, 3] {
        let input: Vec<u8> = (0..=255).cycle().take(size).collect();
        for level in LEVELS {
            compressor.compress(&input, &mut packed, level).unwrap();
            decompress_into(&packed, &mut decoded).unwrap();
            assert_eq!(decoded, input, "{level:?}, {size} bytes");

            let current = (packed.as_ptr(), packed.capacity());
            assert_eq!(*packed_allocation.get_or_insert(current), current);
            assert_eq!((decoded.as_ptr(), decoded.capacity()), decoded_allocation);
        }
    }
}

#[test]
fn compresses_into_slices() {
    let input = b"hello hello hello";
    for level in LEVELS {
        let expected = compress(input, level).unwrap();
        let mut initialized = [0xa5; 64];
        let mut uninitialized = [MaybeUninit::uninit(); 64];
        let initialized_ptr = initialized.as_ptr();
        let uninitialized_ptr = uninitialized.as_ptr().cast::<u8>();
        let encoded = compress_into(input, &mut initialized[..], level).unwrap();
        assert_eq!(encoded, expected);
        assert_eq!(encoded.as_ptr(), initialized_ptr);
        let encoded = compress_into(input, &mut uninitialized[..], level).unwrap();
        assert_eq!(encoded, expected);
        assert_eq!(encoded.as_ptr(), uninitialized_ptr);
        assert!(initialized[expected.len()..].iter().all(|&byte| byte == 0xa5));
    }
}

#[test]
fn decodes_into_slice_prefix() {
    let encoded = b"\x08abcdefgh";
    let mut initialized = [0xa5; 64];
    let mut uninitialized = [MaybeUninit::uninit(); 64];
    let initialized_ptr = initialized.as_ptr();
    let uninitialized_ptr = uninitialized.as_ptr().cast::<u8>();
    let decoded = decompress_into(encoded, &mut initialized[..]).unwrap();
    assert_eq!(decoded, b"abcdefgh");
    assert_eq!(decoded.as_ptr(), initialized_ptr);
    let decoded = decompress_into(encoded, &mut uninitialized[..]).unwrap();
    assert_eq!(decoded, b"abcdefgh");
    assert_eq!(decoded.as_ptr(), uninitialized_ptr);
    assert!(initialized[8..].iter().all(|&byte| byte == 0xa5));
}

#[test]
fn empty_records_fit_empty_slices() {
    let mut output: [u8; 0] = [];
    assert_eq!(decompress_into(b"", &mut output[..]).unwrap(), b"");
    for level in LEVELS {
        assert_eq!(compress_into(b"", &mut output[..], level).unwrap(), b"");
    }
}

#[test]
fn vec_discards_partial_output() {
    let mut output = Vec::with_capacity(64);
    output.extend_from_slice(b"old contents");
    let allocation = (output.as_ptr(), output.capacity());

    assert_eq!(decompress_into(b"a\x80", &mut output), Err(Error::TruncatedReference));
    assert!(output.is_empty());
    assert_eq!((output.as_ptr(), output.capacity()), allocation);

    assert_eq!(decompress_into(b"abc", &mut output).unwrap(), b"abc");
    assert_eq!(output, b"abc");
    assert_eq!((output.as_ptr(), output.capacity()), allocation);
}

#[test]
fn slice_keeps_partial_output() {
    // Capacities below and above the worst-case bound exercise both paths.
    for capacity in [13, 64] {
        let mut output = [0xa5; 64];
        assert_eq!(
            decompress_into(b"ab\x80", &mut output[..capacity]),
            Err(Error::TruncatedReference),
        );
        assert_eq!(&output[..2], b"ab");
        assert!(output[2..].iter().all(|&byte| byte == 0xa5));
        assert_eq!(decompress_into(b"ok", &mut output[..capacity]).unwrap(), b"ok");
    }
}

struct RecordingBuffer {
    storage: [MaybeUninit<u8>; 64],
    prepare_error: Option<Error>,
    capacity_hint: Option<usize>,
    written: Option<usize>,
}

impl RecordingBuffer {
    fn new(prepare_error: Option<Error>) -> Self {
        Self {
            storage: [MaybeUninit::uninit(); 64],
            prepare_error,
            capacity_hint: None,
            written: None,
        }
    }
}

// SAFETY: The fixed storage stays valid after preparation. Only the initialized
// prefix is borrowed by finish, and any unwritten bytes may remain uninitialized.
unsafe impl Buffer for RecordingBuffer {
    unsafe fn prepare(&mut self, capacity_hint: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
        self.capacity_hint = Some(capacity_hint);
        self.written = None;
        if let Some(error) = self.prepare_error {
            return Err(error);
        }
        Ok(&mut self.storage)
    }

    unsafe fn finish(&mut self, written: usize) -> &[u8] {
        assert!(self.capacity_hint.is_some() && self.prepare_error.is_none());
        assert!(self.written.is_none(), "finish called twice after one preparation");
        let prefix = &self.storage[..written];
        self.written = Some(written);
        // SAFETY: The caller guarantees that every byte in the prefix is initialized.
        unsafe { std::slice::from_raw_parts(prefix.as_ptr().cast(), prefix.len()) }
    }
}

#[test]
fn finishes_only_on_success() {
    let mut output = RecordingBuffer::new(None);
    let input = b"hello hello hello";
    let packed = compress_into(input, &mut output, Level::Fast).unwrap();
    let written = packed.len();
    assert_eq!(palmdoc_lz77::decompress(packed).unwrap(), input);
    assert_eq!(output.written, Some(written));

    assert_eq!(decompress_into(b"abc", &mut output).unwrap(), b"abc");
    assert_eq!(output.written, Some(3));

    assert_eq!(decompress_into(b"a\x80", &mut output), Err(Error::TruncatedReference));
    assert_eq!(output.written, None);

    assert_eq!(compress_into(b"", &mut output, Level::Fast).unwrap(), b"");
    assert_eq!(output.capacity_hint, Some(0));
    assert_eq!(output.written, Some(0));
}

#[test]
fn skips_finish_on_prepare_error() {
    let mut output = RecordingBuffer::new(Some(Error::OutputTooSmall));
    assert_eq!(decompress_into(b"a", &mut output), Err(Error::OutputTooSmall));
    assert_eq!(output.capacity_hint, Some(5));
    assert_eq!(output.written, None);

    output.prepare_error = Some(Error::AllocationFailed);
    assert_eq!(
        compress_into(b"a", &mut output, Level::Fast),
        Err(Error::AllocationFailed)
    );
    assert_eq!(output.capacity_hint, Some(2));
    assert_eq!(output.written, None);

    assert_eq!(
        compress_into(b"", &mut output, Level::Fast),
        Err(Error::AllocationFailed)
    );
    assert_eq!(output.capacity_hint, Some(0));
    assert_eq!(output.written, None);
}
