use std::fmt;

/// Errors returned by compression and decompression.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// Memory allocation failed.
    AllocationFailed,
    /// Input length exceeds the supported limit.
    InputTooLarge,
    /// Output capacity is below the required minimum.
    OutputTooSmall,
    /// Fewer literal bytes remain than the run declares.
    TruncatedLiteralRun,
    /// The second byte of a back-reference is missing.
    TruncatedReference,
    /// Back-reference distance is zero or exceeds the decoded size.
    InvalidDistance,
    /// Codec returned an unexpected result.
    UnexpectedFailure,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::AllocationFailed => "memory allocation failed",
            Self::InputTooLarge => "input exceeds the size limit",
            Self::OutputTooSmall => "output buffer is too small",
            Self::TruncatedLiteralRun => "truncated literal run",
            Self::TruncatedReference => "truncated back-reference",
            Self::InvalidDistance => "invalid back-reference distance",
            Self::UnexpectedFailure => "unexpected codec result",
        })
    }
}
impl std::error::Error for Error {}

#[cfg(test)]
mod tests {
    use super::Error;

    #[test]
    fn formats_error_variants() {
        for (error, debug, display) in [
            (Error::AllocationFailed, "AllocationFailed", "memory allocation failed"),
            (Error::InputTooLarge, "InputTooLarge", "input exceeds the size limit"),
            (Error::OutputTooSmall, "OutputTooSmall", "output buffer is too small"),
            (
                Error::TruncatedLiteralRun,
                "TruncatedLiteralRun",
                "truncated literal run",
            ),
            (
                Error::TruncatedReference,
                "TruncatedReference",
                "truncated back-reference",
            ),
            (
                Error::InvalidDistance,
                "InvalidDistance",
                "invalid back-reference distance",
            ),
            (Error::UnexpectedFailure, "UnexpectedFailure", "unexpected codec result"),
        ] {
            assert_eq!(format!("{error:?}"), debug);
            assert_eq!(error.to_string(), display, "{debug}");
        }
    }
}
