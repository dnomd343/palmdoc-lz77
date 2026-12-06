# PalmDOC LZ77

This crate provides high-performance compression and decompression for raw PalmDOC records used in ebooks. It offers three compression levels, with the highest level achieving the theoretical minimum encoded size for each record under the PalmDOC format rules.

Building the bundled native codec requires CMake 3.16 or later and a C++20 compiler.

## Usage

Add `palmdoc-lz77` as a dependency from your Rust project directory.

```sh
cargo add palmdoc-lz77
```

Use `compress` and `decompress` to get owned `Vec<u8>` results.

```rust
use palmdoc_lz77::{compress, decompress, Error, Level};

fn main() -> Result<(), Error> {
    let data = b"hello hello hello";
    let packed = compress(data, Level::Fast)?;
    println!("Compressed bytes: {packed:02x?}");

    assert_eq!(decompress(&packed)?, data);
    Ok(())
}
```

Use `compress_into` and `decompress_into` to write into a caller-provided buffer. Both return a slice of the bytes written. A reusable `Vec<u8>` grows as needed. For a fixed-size slice, allow twice the input length for compression, or five times the compressed input length for decompression.

```rust
use palmdoc_lz77::{compress_into, decompress_into, Error, Level};

fn main() -> Result<(), Error> {
    let data = b"hello hello hello";
    let mut packed = Vec::new();
    compress_into(data, &mut packed, Level::Balanced)?;
    println!("Compressed bytes: {packed:02x?}");

    let mut buffer = [0; 64];
    let decoded = decompress_into(&packed, &mut buffer[..])?;
    assert_eq!(decoded, data);
    Ok(())
}
```

Create a `Compressor` once when compressing multiple records. It reuses the internal compression workspace across calls, and you can reuse the same output buffer for each independent record.

```rust
use palmdoc_lz77::{Compressor, Error, Level};

fn main() -> Result<(), Error> {
    let records: [&[u8]; 3] = [b"first", b"second", b"third"];
    let mut buffer = Box::<[u8]>::new_uninit_slice(64);

    let mut ctx = Compressor::new()?;
    for record in records {
        let packed = ctx.compress(record, &mut buffer[..], Level::Best)?;
        println!("Compressed bytes: {packed:02x?}");
    }
    Ok(())
}
```

## License

MIT ©2026 [@dnomd343](https://github.com/dnomd343)
