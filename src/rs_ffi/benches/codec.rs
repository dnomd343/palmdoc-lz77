use palmdoc_lz77::{compress, decompress, decompress_into, Compressor, Level};
use std::{
    env, fs,
    hint::black_box,
    mem::MaybeUninit,
    path::Path,
    time::{Duration, Instant},
};

fn measure(mut operation: impl FnMut(), smoke: bool) -> (u64, f64) {
    if smoke {
        operation();
        return (1, 0.0);
    }
    let warmup = Instant::now();
    while warmup.elapsed() < Duration::from_millis(10) {
        operation();
    }
    let start = Instant::now();
    let mut iterations = 0;
    const BATCH_SIZE: u64 = 32;
    loop {
        for _ in 0..BATCH_SIZE {
            operation();
        }
        iterations += BATCH_SIZE;
        let elapsed = start.elapsed();
        if elapsed >= Duration::from_millis(40) {
            return (iterations, elapsed.as_secs_f64() / iterations as f64);
        }
    }
}

fn main() {
    let arguments: Vec<_> = env::args().skip(1).collect();
    let single_round = arguments.iter().any(|arg| arg == "--single-round");
    let timed = single_round || arguments.iter().any(|arg| arg == "--bench");
    let smoke = !timed || arguments.iter().any(|arg| arg == "--test");
    let directory = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../benchmarks/datasets/blocks");
    let mut paths: Vec<_> = fs::read_dir(directory)
        .expect("benchmark corpus must be available in the repository")
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|extension| extension == "raw"))
        .collect();
    paths.sort();
    assert!(!paths.is_empty(), "benchmark corpus must not be empty");
    let samples: Vec<_> = paths
        .iter()
        .map(|path| {
            let name = path.file_stem().unwrap().to_str().unwrap().to_owned();
            let input = fs::read(path).unwrap();
            let packed = compress(&input, Level::Best).unwrap();
            assert_eq!(decompress(&packed).unwrap(), input);
            (name, input, packed)
        })
        .collect();

    println!("round,operation,variant,sample,bytes,iterations,ns_per_call");
    for round in 1..=if smoke || single_round { 1 } else { 3 } {
        for (name, input, packed) in &samples {
            macro_rules! compression {
                ($label:literal, $level:ident) => {{
                    let mut compressor = Compressor::new();
                    let mut output = vec![MaybeUninit::uninit(); 2 * input.len()];
                    let encoded = compressor
                        .compress(input, &mut output[..], Level::$level)
                        .unwrap();
                    assert_eq!(decompress(encoded).unwrap(), *input);
                    let (iterations, seconds) = measure(
                        || {
                            black_box(
                                compressor
                                    .compress(black_box(input), &mut output[..], Level::$level)
                                    .unwrap(),
                            );
                        },
                        smoke,
                    );
                    println!(
                        "{round},{},fixed,{name},{},{iterations},{:.3}",
                        $label,
                        input.len(),
                        seconds * 1e9
                    );
                }};
            }
            compression!("fast", Fast);
            compression!("balanced", Balanced);
            compression!("best", Best);
            let mut output = vec![MaybeUninit::uninit(); 5 * packed.len()];
            assert_eq!(decompress_into(packed, &mut output[..]).unwrap(), *input);
            let (iterations, seconds) = measure(
                || {
                    black_box(decompress_into(black_box(packed), &mut output[..]).unwrap());
                },
                smoke,
            );
            println!(
                "{round},decompress,fixed,{name},{},{iterations},{:.3}",
                input.len(),
                seconds * 1e9
            );
        }
    }
}
