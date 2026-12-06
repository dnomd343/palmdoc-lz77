use std::{env, path::PathBuf};

fn main() {
    println!("cargo:rerun-if-env-changed=DOCS_RS");
    // Documentation only needs the Rust declarations, not the native library.
    if env::var_os("DOCS_RS").is_some() {
        return;
    }

    let source = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap()).join("palmdoc_lz77");
    println!("cargo:rerun-if-changed={}", source.display());

    let dst = cmake::Config::new(&source).build();
    println!(
        "cargo:rustc-link-search=native={}",
        dst.join("lib").display()
    );
    println!("cargo:rustc-link-lib=static=palmdoc_lz77_c");
}
