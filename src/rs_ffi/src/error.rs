use std::fmt;

/// A codec, input-size or recoverable allocation error.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// The supplied storage does not meet the native codec's capacity requirement.
    OutputTooSmall,
    /// The compressed input is malformed.
    InvalidInput,
    /// The input length or its output bound exceeds a supported limit.
    InputTooLarge,
    /// Context creation or Rust output reservation failed.
    AllocationFailed,
    /// The native codec returned an unexpected error or an invalid output length.
    NativeFailure,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::OutputTooSmall => "output buffer is too small",
            Self::InvalidInput => "malformed PalmDOC data",
            Self::InputTooLarge => "input exceeds the supported size",
            Self::AllocationFailed => "allocation failed",
            Self::NativeFailure => "unexpected native codec result",
        })
    }
}
impl std::error::Error for Error {}
