# PalmDOC LZ77

This package provides high-performance compression and decompression for raw PalmDOC records used in ebooks. It offers three compression levels, with the highest level achieving the theoretical minimum encoded size for each record under the PalmDOC format rules.

Requires Python 3.12 or later. Source builds require CMake 3.18 or later, Python development headers, and a C++20 compiler.

## Benchmarks

Benchmarks ran on an Apple M4 with macOS and CPython 3.12, using 42 records (170,932 uncompressed bytes). The baseline is the native PalmDOC extension from [Calibre 9.20.0](https://github.com/kovidgoyal/calibre/blob/v9.20.0/src/calibre/ebooks/compression/palmdoc.c).

Compression throughput is the median of three rounds, each with 300 passes through the corpus. Fast mode reached **3.6× Calibre's throughput**. Balanced mode reached **1.58× Calibre's throughput** and produced **2.3% smaller output**.

| Compressor | Median throughput | Relative | Total compressed size |
| --- | ---: | ---: | ---: |
| Calibre 9.20.0 | 183 MiB/s | 1.00× | 93,977 bytes |
| `fast` | 661 MiB/s | 3.61× | 94,720 bytes |
| `balanced` | 289 MiB/s | 1.58× | 91,855 bytes |
| `best` | 37 MiB/s | 0.20× | 87,086 bytes |

Both decoders read the same records over 3,000 passes in one round. Measured in uncompressed bytes per second, this package reached **1.9× Calibre's throughput**.

| Decoder | Decompression throughput | Relative |
| --- | ---: | ---: |
| Calibre 9.20.0 | 1,216 MiB/s | 1.00× |
| palmdoc-lz77 | 2,345 MiB/s | 1.93× |

## Installation

Install the package from PyPI:

```sh
python -m pip install palmdoc-lz77
```

To install from a Git checkout, run these commands from the repository root:

```sh
git submodule update --init --recursive
python -m pip install ./src/py_ffi/packing
```

## Usage

Use `compress` and `decompress` for a single record, they both return `bytes` . The compression level defaults to `balanced` and also accepts `fast` or `best` .

```python
from palmdoc_lz77 import compress, decompress

data = b'hello hello hello'
packed = compress(data, level='fast')
print(packed.hex(' '))
assert decompress(packed) == data
```

Use `compress_blocks` to split input into independently compressed records and return them as a list of `bytes` , it accepts the same compression levels via `level=` . Use `decompress_blocks` to decode records from a shared buffer. Pass a list of `(start, end)` pairs giving byte offsets into the compressed buffer, with `end` excluded. The result joins the decoded records in the order of the ranges.

```python
from itertools import accumulate, pairwise
from palmdoc_lz77 import compress_blocks, decompress_blocks

data = b'One more page. One more chapter. One more book.'
records = compress_blocks(data, block_size=16, level='best')
print([record.hex(' ') for record in records])

offsets = accumulate(map(len, records), initial=0)
assert decompress_blocks(b''.join(records), list(pairwise(offsets))) == data
```

## License

MIT ©2026 [@dnomd343](https://github.com/dnomd343)
