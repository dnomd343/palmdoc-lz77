//! PalmDOC compression and decompression for independent records.
//!
//! Use [`Compressor`] to reuse workspace and [`Buffer`] to supply output storage.
//!
//! ```
//! use palmdoc_lz77::{compress, decompress, decompress_into, Compressor, Level};
//!
//! let data = b"hello hello hello";
//! let packed = compress(data, Level::Fast)?;
//! assert_eq!(decompress(&packed)?, data);
//!
//! let mut compressor = Compressor::new()?;
//! let mut packed = Vec::new();
//! let mut decoded = Vec::new();
//! for record in [b"first".as_slice(), b"second"] {
//!     compressor.compress(record, &mut packed, Level::Balanced)?;
//!     decompress_into(&packed, &mut decoded)?;
//!     assert_eq!(decoded, record);
//! }
//! # Ok::<(), palmdoc_lz77::Error>(())
//! ```
//!
//! Input is record data without container metadata. Internal C++ workspace
//! allocation failure terminates the process; Rust output and context creation
//! report recoverable allocation failures.

// Carry the C++ runtime link directives to downstream binaries.
extern crate link_cplusplus;

mod buffer;
mod codec;
mod error;
mod ffi;

pub use buffer::Buffer;
pub use codec::{compress, compress_into, decompress, decompress_into, Compressor, Level};
pub use error::Error;
