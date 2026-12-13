//! PalmDOC LZ77 compression and decompression for independent records.
//!
//! Pass one record at a time. The caller handles container metadata and record
//! boundaries. Choose a compression preset with [`Level`].
//!
//! # Allocate output
//!
//! [`compress`] and [`decompress`] return the result in a new vector.
//!
//! ```
//! use palmdoc_lz77::{compress, decompress, Level};
//!
//! let record = b"hello hello hello";
//! let packed = compress(record, Level::Fast)?;
//! assert_eq!(decompress(&packed)?, record);
//! # Ok::<(), palmdoc_lz77::Error>(())
//! ```
//!
//! # Write into fixed buffers
//!
//! [`compress_into`] and [`decompress_into`] accept a [`Buffer`] and return its
//! initialized prefix. Pass arrays as mutable slices of `u8` or
//! `MaybeUninit<u8>`. See the function docs for output capacity requirements.
//!
//! ```
//! use palmdoc_lz77::{compress_into, decompress_into, Level};
//! use std::mem::MaybeUninit;
//!
//! const RECORD: &[u8] = b"hello hello hello";
//! const PACKED_CAPACITY: usize = 2 * RECORD.len();
//!
//! let mut packed_storage = [MaybeUninit::uninit(); PACKED_CAPACITY];
//! let mut decoded_storage = [0; 5 * PACKED_CAPACITY];
//! let packed = compress_into(RECORD, &mut packed_storage[..], Level::Best)?;
//! let decoded = decompress_into(packed, &mut decoded_storage[..])?;
//! assert_eq!(decoded, RECORD);
//! # Ok::<(), palmdoc_lz77::Error>(())
//! ```
//!
//! # Reuse workspace and output buffers
//!
//! Use [`Compressor`] to reuse compression workspace across records. Passing
//! the same vectors as output lets each call reuse their available capacity.
//!
//! ```
//! use palmdoc_lz77::{decompress_into, Compressor, Level};
//!
//! let mut compressor = Compressor::new();
//! let mut packed = Vec::new();
//! let mut decoded = Vec::new();
//! for record in [b"first".as_slice(), b"second"] {
//!     let encoded = compressor.compress(record, &mut packed, Level::Balanced)?;
//!     assert_eq!(decompress_into(encoded, &mut decoded)?, record);
//! }
//! # Ok::<(), palmdoc_lz77::Error>(())
//! ```
//!
//! See [`Error`] for failure conditions and [`Buffer`] for the output state
//! after an error.

// Carry the C++ runtime link directives to downstream binaries.
extern crate link_cplusplus;

mod buffer;
mod codec;
mod error;
mod ffi;

pub use buffer::Buffer;
pub use codec::{compress, compress_into, decompress, decompress_into, Compressor, Level};
pub use error::Error;
