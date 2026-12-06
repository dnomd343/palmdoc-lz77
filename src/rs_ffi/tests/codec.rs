use palmdoc_lz77::{
    compress, compress_into, decompress, decompress_into, Compressor, Error, Level,
};

const LEVELS: [Level; 3] = [Level::Fast, Level::Balanced, Level::Best];

#[test]
fn roundtrip() {
    let binary: Vec<u8> = (0..=255).cycle().take(4096).collect();
    let repeated = vec![b'a'; 4096];
    let text = "PalmDOC：你好，世界！\n".repeat(128);
    for data in [b"".as_slice(), &binary[..], &repeated, text.as_bytes()] {
        for level in LEVELS {
            assert_eq!(decompress(&compress(data, level).unwrap()).unwrap(), data);
        }
    }
}

#[test]
fn known_tokens() {
    // A fixed decoder oracle independent of our compressor.
    assert_eq!(decompress(&[b'a', 0x80, 0x08, 0xe2]).unwrap(), b"aaaa b");
    assert_eq!(decompress(&[3, 0, 0x80, 0xff]).unwrap(), [0, 0x80, 0xff]);
}

#[test]
fn malformed_streams() {
    // Truncated raw run/reference, zero distance, and reference beyond history.
    for data in [&[3, 1, 2][..], &[0x80], &[0x80, 0], &[b'a', 0x80, 0x10]] {
        assert_eq!(decompress(data), Err(Error::InvalidInput), "{data:?}");
    }
}

#[test]
fn reusable_context() {
    let mut context = Compressor::new().unwrap();
    for size in [4096, 0, 17, 8192, 3, 4096] {
        let input: Vec<u8> = (0..=255).cycle().take(size).collect();
        for level in LEVELS {
            let mut storage = Vec::new();
            let packed = context.compress(&input, &mut storage, level).unwrap();
            assert_eq!(decompress(packed).unwrap(), input);
            assert_eq!(packed, compress(&input, level).unwrap());
        }
    }
}

#[test]
fn context_moves_between_threads() {
    let mut ctx = Compressor::new().unwrap();
    ctx.compress(b"first record", &mut Vec::new(), Level::Best)
        .unwrap();
    let mut ctx = std::thread::spawn(move || {
        assert_eq!(
            decompress(
                ctx.compress(b"second record", &mut Vec::new(), Level::Fast)
                    .unwrap()
            )
            .unwrap(),
            b"second record"
        );
        ctx
    })
    .join()
    .unwrap();
    assert_eq!(
        decompress(
            ctx.compress(b"third", &mut Vec::new(), Level::Balanced)
                .unwrap()
        )
        .unwrap(),
        b"third"
    );
}

#[test]
fn output_buffers_match_owned_results_and_reuse_capacity() {
    for level in LEVELS {
        let mut context = Compressor::new().unwrap();
        let mut packed = vec![0xdd; 32];
        let mut decoded = vec![0xee; 32];
        let mut allocations = None;
        for size in [8192, 0, 17, 4096, 3] {
            let input: Vec<u8> = (0..=255).cycle().take(size).collect();
            context.compress(&input, &mut packed, level).unwrap();
            assert_eq!(packed, compress(&input, level).unwrap());
            decompress_into(&packed, &mut decoded).unwrap();
            assert_eq!(decoded, input);
            let current = (
                packed.as_ptr(),
                packed.capacity(),
                decoded.as_ptr(),
                decoded.capacity(),
            );
            assert_eq!(*allocations.get_or_insert(current), current);
        }
    }
}

#[test]
fn failed_decode_discards_partial_output_and_can_be_reused() {
    let mut output = Vec::with_capacity(1024);
    for invalid in [&[b'a', 3, 1, 2][..], &[b'a', 0x80, 0], &[b'a', 0x80, 0x10]] {
        output.extend_from_slice(b"old contents");
        let allocation = (output.as_ptr(), output.capacity());
        assert_eq!(
            decompress_into(invalid, &mut output),
            Err(Error::InvalidInput)
        );
        assert!(output.is_empty());
        assert_eq!((output.as_ptr(), output.capacity()), allocation);
        decompress_into(&[b'a', 0x80, 0x08, 0xe2], &mut output).unwrap();
        assert_eq!(output, b"aaaa b");
        assert_eq!((output.as_ptr(), output.capacity()), allocation);
    }
}

#[test]
fn fixed_buffers_and_capacity_errors() {
    use std::mem::MaybeUninit;
    let input = b"hello hello hello";
    let mut context = Compressor::new().unwrap();
    for level in LEVELS {
        let mut storage = [MaybeUninit::uninit(); 128];
        let packed = context.compress(input, &mut storage[..], level).unwrap();
        let mut decoded = [0xa5; 640];
        let len = decompress_into(packed, &mut decoded[..]).unwrap().len();
        assert_eq!(&decoded[..len], input);
        assert!(decoded[len..].iter().all(|&b| b == 0xa5));
        let mut uninit = [MaybeUninit::uninit(); 640];
        assert_eq!(decompress_into(packed, &mut uninit[..]).unwrap(), input);
        assert_eq!(
            decompress_into(packed, &mut decoded[..1]),
            Err(Error::OutputTooSmall)
        );
        let mut tiny = [0; 1];
        let result = context.compress(input, &mut tiny[..], level);
        assert_eq!(result, Err(Error::OutputTooSmall));
    }
    let mut empty: [u8; 0] = [];
    assert_eq!(decompress_into(b"", &mut empty[..]).unwrap(), b"");
    assert_eq!(
        context.compress(b"", &mut empty[..], Level::Fast).unwrap(),
        b""
    );
    let mut initialized = [0xa5; 64];
    assert_eq!(
        decompress_into(&[b'a', 0x80, 0], &mut initialized[..]),
        Err(Error::InvalidInput)
    );
    assert!(initialized.iter().all(|&b| b == b'a' || b == 0xa5));
    assert_eq!(decompress_into(b"ok", &mut initialized[..]).unwrap(), b"ok");
}

#[test]
fn custom_buffer_tracks_committed_length() {
    use palmdoc_lz77::Buffer;
    use std::mem::MaybeUninit;
    struct Custom {
        storage: [MaybeUninit<u8>; 128],
        len: usize,
    }
    // SAFETY: fixed storage remains stable and length is published only after
    // the codec proves the initialized prefix. Errors leave length zero.
    unsafe impl Buffer for Custom {
        unsafe fn prepare(&mut self, _: usize) -> Result<&mut [MaybeUninit<u8>], Error> {
            self.len = 0;
            Ok(&mut self.storage)
        }
        unsafe fn finish(&mut self, written: usize) -> &[u8] {
            self.len = written;
            // SAFETY: caller guarantees the prepared prefix was initialized.
            unsafe { std::slice::from_raw_parts(self.storage.as_ptr().cast(), written) }
        }
    }
    let mut output = Custom {
        storage: [MaybeUninit::uninit(); 128],
        len: 0,
    };
    assert_eq!(decompress_into(b"abc", &mut output).unwrap(), b"abc");
    assert_eq!(output.len, 3);
    assert_eq!(
        decompress_into(&[b'a', 0x80, 0], &mut output),
        Err(Error::InvalidInput)
    );
    assert_eq!(output.len, 0);
}

#[test]
fn temporary_context_writes_caller_storage() {
    use std::mem::MaybeUninit;
    let input = b"hello hello hello";
    for level in LEVELS {
        let expected = compress(input, level).unwrap();
        let mut output = Vec::with_capacity(2 * input.len());
        let allocation = (output.as_ptr(), output.capacity());
        for data in [input.as_slice(), b"".as_slice(), input.as_slice()] {
            let packed = compress_into(data, &mut output, level).unwrap();
            assert_eq!(decompress(packed).unwrap(), data);
            assert_eq!((output.as_ptr(), output.capacity()), allocation);
        }
        let mut uninit = [MaybeUninit::uninit(); 64];
        assert_eq!(
            compress_into(input, &mut uninit[..], level).unwrap(),
            expected
        );
        let mut bytes = [0; 64];
        assert_eq!(
            compress_into(input, &mut bytes[..], level).unwrap(),
            expected
        );
        assert_eq!(
            compress_into(input, &mut bytes[..1], level),
            Err(Error::OutputTooSmall)
        );
    }
}
