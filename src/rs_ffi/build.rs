use std::env;

fn main() {
    println!("cargo:rerun-if-env-changed=DOCS_RS");
    if env::var_os("DOCS_RS").is_some() {
        return;
    }

    println!("cargo:rerun-if-changed=CMakeLists.txt");
    println!("cargo:rerun-if-changed=include");
    println!("cargo:rerun-if-changed=src/ffi");

    let dst = cmake::Config::new(".")
        .define("PALMDOC_RUST_FFI:BOOL", "ON")
        .define("PALMDOC_ENABLE_TESTING:BOOL", "OFF")
        .define("PALMDOC_ENABLE_FUZZING:BOOL", "OFF")
        .define("PALMDOC_ENABLE_BENCHMARK:BOOL", "OFF")
        .define("CARGO_PKG_VERSION", env!("CARGO_PKG_VERSION"))
        .build();
    println!("cargo:rustc-link-search=native={}", dst.join("lib").display());
    println!("cargo:rustc-link-lib=static=palmdoc_lz77_ffi");
}
