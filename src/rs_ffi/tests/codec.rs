use palmdoc_lz77::{compress, decompress, decompress_into, Compressor, Error, Level};

const LEVELS: [Level; 3] = [Level::Fast, Level::Balanced, Level::Best];

#[test]
fn roundtrips_all_levels() {
    let binary: Vec<u8> = (0..=255).cycle().take(4096).collect();
    let repeated = vec![b'a'; 4096];
    let text = "PalmDOC：你好，世界！\n".repeat(128);
    for data in [b"".as_slice(), &binary[..], &repeated, text.as_bytes()] {
        for level in LEVELS {
            assert_eq!(decompress(&compress(data, level).unwrap()).unwrap(), data, "{level:?}");
        }
    }
}

#[test]
fn decodes_known_tokens() {
    // A fixed decoder oracle independent of our compressor.
    assert_eq!(decompress(&[b'a', 0x80, 0x08, 0xe2]).unwrap(), b"aaaa b");
    assert_eq!(decompress(&[3, 0, 0x80, 0xff]).unwrap(), [0, 0x80, 0xff]);
}

#[test]
fn rejects_malformed_streams() {
    // Leave enough space to reach the malformed token on both decode paths.
    for (data, error) in [
        (&[b'a', 3, 1, 2][..], Error::TruncatedLiteralRun),
        (&[b'a', b'b', 0x80][..], Error::TruncatedReference),
        (&[b'a', 0x80, 0][..], Error::InvalidDistance),
        (&[b'a', 0x80, 0x10][..], Error::InvalidDistance),
    ] {
        assert_eq!(decompress(data), Err(error), "worst-case capacity, input {data:?}");
        let mut output = [0; 18];
        // Stay below the worst-case bound to select checked decoding.
        let capacity = data.len() * 5 - 2;
        assert_eq!(
            decompress_into(data, &mut output[..capacity]),
            Err(error),
            "checked decoding, input {data:?}",
        );
    }
}

#[test]
fn reused_context_matches_fresh() {
    let mut context = Compressor::new();
    for size in [4096, 0, 17, 8192, 3, 4096] {
        let input: Vec<u8> = (0..=255).cycle().take(size).collect();
        for level in LEVELS {
            let mut storage = Vec::new();
            let packed = context.compress(&input, &mut storage, level).unwrap();
            assert_eq!(packed, compress(&input, level).unwrap(), "{level:?}, {size} bytes");
        }
    }
}

#[test]
fn context_moves_across_threads() {
    let mut compressor = Compressor::new();
    for level in LEVELS {
        compressor.compress(b"first record", &mut Vec::new(), level).unwrap();
    }

    let worker = std::thread::Builder::new().spawn(move || {
        let mut packed = Vec::new();
        for level in LEVELS {
            compressor.compress(b"second record", &mut packed, level).unwrap();
            assert_eq!(decompress(&packed).unwrap(), b"second record", "{level:?}");
        }
    });

    match worker {
        Ok(worker) => worker.join().unwrap(),
        // The spawn call checks Send even where threads are unsupported.
        Err(error) if error.kind() == std::io::ErrorKind::Unsupported => {}
        Err(error) => panic!("could not spawn worker: {error}"),
    }
}

#[test]
fn checks_compression_capacity() {
    let input = b"hello hello hello";
    let mut context = Compressor::new();
    for level in LEVELS {
        let expected = compress(input, level).unwrap();
        let mut output = vec![0xa5; expected.len()];
        for capacity in [0, 1, expected.len() - 1] {
            output.fill(0xa5);
            assert_eq!(
                context.compress(input, &mut output[..capacity], level),
                Err(Error::OutputTooSmall),
                "{level:?}, capacity {capacity}",
            );
            assert!(output[capacity..].iter().all(|&byte| byte == 0xa5));
        }
        assert_eq!(
            context.compress(input, &mut output[..], level).unwrap(),
            expected,
            "{level:?}"
        );
    }
}

#[test]
fn checks_decompression_capacity() {
    let encoded = b"\x08abcdefgh";
    let mut decoded = [0xa5; 10];
    for capacity in [0, 1, 7] {
        decoded.fill(0xa5);
        assert_eq!(
            decompress_into(encoded, &mut decoded[..capacity]),
            Err(Error::OutputTooSmall),
            "capacity {capacity}",
        );
        assert!(decoded[capacity..].iter().all(|&byte| byte == 0xa5));
    }
    assert_eq!(decompress_into(encoded, &mut decoded[..]).unwrap(), b"abcdefgh");
}
