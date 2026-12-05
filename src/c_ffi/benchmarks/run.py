#!/usr/bin/env python3
"""Measure the three independent C compression APIs and decompression."""

import argparse
import hashlib
import json
import math
import os
import statistics
import subprocess
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PROJECT_ROOT = ROOT.parents[2]
OPERATIONS = ('compress-fast', 'compress-balanced', 'compress-best', 'decompress')
VARIANTS = ('c',)


def collect_cases(corpus):
    paths = sorted(corpus.rglob('*.raw'))
    if not paths:
        raise ValueError(f'No .raw samples in {corpus}')
    cases = {}
    for path in paths:
        size = path.stat().st_size
        if size == 0:
            raise ValueError(f'Empty sample: {path}')
        for operation in OPERATIONS:
            key = f'{operation}/{path.stem}'
            if key in cases:
                raise ValueError(f'Duplicate sample name: {path.stem}')
            cases[key] = dict(
                sample=path.stem, corpus='corpus', operation=operation, input_bytes=size
            )
    return cases


def throughput(size, ns):
    return size * 1e9 / ns / 1048576


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        '--build-dir', type=Path, default=PROJECT_ROOT / 'build/c-benchmark'
    )
    parser.add_argument(
        '--corpus', type=Path, default=PROJECT_ROOT / 'benchmarks/datasets/blocks'
    )
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument(
        '--min-time',
        type=float,
        default=0.04,
        help='minimum seconds per case, excluding calibration',
    )
    parser.add_argument(
        '--warmup', type=float, default=0.01, help='warmup seconds per case'
    )
    args = parser.parse_args()
    if (
        args.rounds < 1
        or not math.isfinite(args.min_time)
        or args.min_time <= 0
        or not math.isfinite(args.warmup)
        or args.warmup < 0
    ):
        parser.error('rounds/min-time must be positive; warmup must be nonnegative')
    bench = (
        args.build_dir
        / ('palmdoc_c_bench.exe' if os.name == 'nt' else 'palmdoc_c_bench')
    ).resolve()
    if not bench.is_file():
        parser.error(f'Build palmdoc_c_bench first: {bench}')
    return args, bench


def prepare_cases(corpus):
    cases = collect_cases(corpus)
    for case in cases.values():
        case['trials'] = {variant: [] for variant in VARIANTS}
    return cases


def run_rounds(args, bench, cases, out, metadata):
    command = [
        str(bench),
        str(args.corpus.resolve()),
        f'--benchmark_min_time={args.min_time}s',
        f'--benchmark_min_warmup_time={args.warmup}',
        '--benchmark_enable_random_interleaving=true',
        '--benchmark_repetitions=1',
        '--benchmark_format=json',
    ]
    for round_index in range(args.rounds):
        print(
            f'Round {round_index + 1}/{args.rounds}: randomized C API cases', flush=True
        )
        start = time.monotonic()
        result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        elapsed = time.monotonic() - start
        stem = f'round-{round_index + 1}'
        (out / f'{stem}.json').write_text(result.stdout)
        (out / f'{stem}.stderr').write_text(result.stderr)
        metadata['runs'].append(
            dict(round=round_index + 1, seconds=elapsed, command=command)
        )
        if result.returncode:
            raise RuntimeError(f'{stem}: {result.stderr}')
        record_round(json.loads(result.stdout), cases)
        print(f'  {elapsed:.2f}s', flush=True)


def record_round(data, cases):
    remaining = {(variant, name) for name, case in cases.items() for variant in VARIANTS}
    for row in data['benchmarks']:
        variant, _, name = row['name'].partition('/')
        name = name.removesuffix('/real_time')
        if (
            (variant, name) not in remaining
            or row.get('error_occurred')
            or row['time_unit'] != 'ns'
        ):
            raise ValueError(f'Invalid result: {row}')
        remaining.remove((variant, name))
        ns = row['real_time']
        case = cases[name]
        size = row['output_bytes']
        if (
            not math.isfinite(ns)
            or ns <= 0
            or size != case.setdefault('output_bytes', size)
        ):
            raise ValueError(f'Invalid timing/output size: {row}')
        if case['operation'] == 'decompress' and size != case['input_bytes']:
            raise ValueError(f'Invalid decoded size: {row}')
        case['trials'][variant].append(ns)
    if remaining:
        raise ValueError(f'Missing cases: {remaining}')


def aggregate_cases(cases, rounds):
    rows = list(cases.values())
    for row in rows:
        row['median_ns'] = {v: statistics.median(row['trials'][v]) for v in VARIANTS}
    aggregates = []
    groups = {'corpus': rows}
    for group, members in groups.items():
        for operation in OPERATIONS:
            subset = [r for r in members if r['operation'] == operation]
            ns = {v: sum(r['median_ns'][v] for r in subset) for v in VARIANTS}
            size = sum(r['input_bytes'] for r in subset)
            aggregates.append(
                dict(
                    group=group,
                    operation=operation,
                    mib_s={v: throughput(size, ns[v]) for v in VARIANTS},
                )
            )
    return aggregates


def write_report(out, args, metadata, cases, aggregates):
    (out / 'results.json').write_text(
        json.dumps(
            dict(metadata=metadata, cases=cases, aggregates=aggregates), indent=2
        )
        + '\n'
    )
    lines = [
        '# C API performance',
        '',
        f'{args.rounds} randomized runs; {len(metadata["sha256"])} corpus records.',
        'Only public C APIs are measured; cases are randomly ordered each round.',
        f'Minimum {args.min_time}s/case, warmup {args.warmup}s; calibration adds time.',
        'Throughput uses the sum of per-record median times.',
        'Contexts/buffers are reused; validation and allocation are outside timing. Decode uses Best streams.',
        'Small differences in short runs may be noise. Decode has one C entry point.',
        '',
        '| Dataset | Operation | C API MiB/s |',
        '|---|---|---:|',
    ]
    for row in aggregates:
        lines.append(
            f'| {row["group"]} | {row["operation"]} | {row["mib_s"]["c"]:.2f} |'
        )
    (out / 'REPORT.md').write_text('\n'.join(lines) + '\n')
    print(out / 'REPORT.md')


def main():
    args, bench = parse_args()
    cases = prepare_cases(args.corpus)
    results = ROOT / 'results'
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='c-ffi-', dir=results))
    manifest = {
        str(p.relative_to(args.corpus)): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in sorted(args.corpus.rglob('*.raw'))
    }
    metadata = dict(
        interface='public C API',
        order='randomized variant/sample pairs within each round',
        corpus=str(args.corpus.resolve()),
        sha256=manifest,
        rounds=args.rounds,
        min_time=args.min_time,
        warmup=args.warmup,
        executable=str(bench),
        runs=[],
    )
    run_rounds(args, bench, cases, out, metadata)
    aggregates = aggregate_cases(cases, args.rounds)
    write_report(out, args, metadata, cases, aggregates)


if __name__ == '__main__':
    main()
