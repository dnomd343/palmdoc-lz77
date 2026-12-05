#!/usr/bin/env python3
"""Measure compression and decompression using palmdoc_bench."""

import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
OPERATIONS = ('compress-fast', 'compress-balanced', 'compress-best', 'decompress')
ROUNDS = 3


def collect_cases(source):
    paths = sorted(source.rglob('*.raw'))
    if not paths:
        raise ValueError(f'No .raw samples in {source}')
    cases = {}
    for path in paths:
        size = path.stat().st_size
        if not size:
            raise ValueError(f'Empty sample: {path}')
        prefix, separator, _ = path.stem.partition('_')
        group = prefix if path.parent == source and separator and prefix[:2].isdigit() else path.parent.name
        for operation in OPERATIONS:
            key = f'{operation}/{path.stem}'
            if key in cases:
                raise ValueError(f'Duplicate sample filename: {path.name}')
            cases[key] = dict(
                sample=path.stem,
                corpus=group,
                operation=operation,
                input_bytes=size,
                trial_ns=[],
            )
    return cases


def measure(bench, source, cases):
    command = [
        str(bench),
        str(source),
        '--benchmark_format=json',
        '--benchmark_min_time=0.04s',
        '--benchmark_min_warmup_time=0.01',
    ]
    for round_number in range(1, ROUNDS + 1):
        print(f'Round {round_number}/{ROUNDS}', flush=True)
        result = subprocess.run(command, capture_output=True, timeout=600)
        if result.returncode:
            raise RuntimeError(result.stderr.decode(errors='replace'))

        remaining = set(cases)
        for row in json.loads(result.stdout)['benchmarks']:
            key = row['name'].removesuffix('/real_time')
            if key not in remaining or row.get('error_occurred') or row['time_unit'] != 'ns':
                raise ValueError(f'Invalid benchmark result: {key}')
            remaining.remove(key)

            case = cases[key]
            elapsed = row['real_time']
            output_size = row['output_bytes']
            expected_size = case['input_bytes'] if case['operation'] == 'decompress' else output_size
            if elapsed <= 0 or output_size != case.setdefault('output_bytes', expected_size):
                raise ValueError(f'Invalid benchmark result: {key}')
            case['trial_ns'].append(elapsed)
        if remaining:
            raise ValueError(f'Incomplete results in round {round_number}')


def throughput(size, ns):
    return size * 1e9 / ns / 1048576


def summarize(rows):
    for row in rows:
        row['ns_per_call'] = statistics.median(row['trial_ns'])
        row['mib_per_second'] = throughput(row['input_bytes'], row['ns_per_call'])
        row['output_ratio'] = row['output_bytes'] / row['input_bytes']
    aggregate = []
    for group in ['all', *sorted({row['corpus'] for row in rows})]:
        for operation in OPERATIONS:
            subset = [
                row for row in rows if row['operation'] == operation and (group == 'all' or row['corpus'] == group)
            ]
            raw_size = sum(row['input_bytes'] for row in subset)
            output_size = sum(row['output_bytes'] for row in subset)
            ns = sum(row['ns_per_call'] for row in subset)
            aggregate.append(
                dict(
                    corpus=group,
                    operation=operation,
                    input_bytes=raw_size,
                    output_bytes=output_size,
                    output_ratio=output_size / raw_size,
                    mib_per_second=throughput(raw_size, ns),
                )
            )
    return aggregate


def write_report(out, rows, aggregate):
    lines = [
        '# PalmDOC benchmark',
        '',
        'Throughput uses original bytes and the per-sample median wall time over three runs.',
        'Each round measures all operations. Decompression uses Best-tier streams.',
        'Timing reuses codec workspace and excludes input loading, validation and setup.',
        '',
        'Output ratio is compressed bytes / original bytes for compression.',
    ]
    for label, key, results in [('Group', 'corpus', aggregate), ('Sample', 'sample', rows)]:
        lines.extend(['', f'| {label} | Operation | MiB/s | Output ratio |', '|---|---|---:|---:|'])
        for row in results:
            name = row[key]
            operation = row['operation']
            speed = row['mib_per_second']
            ratio = '-' if operation == 'decompress' else format(row['output_ratio'], '.3f')
            lines.append(f'| {name} | {operation} | {speed:.2f} | {ratio} |')
    (out / 'REPORT.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, default=ROOT.parent / 'build/cpp-benchmark')
    parser.add_argument('--corpus', type=Path, default=ROOT / 'datasets/blocks')
    args = parser.parse_args()
    executable_name = 'palmdoc_bench.exe' if os.name == 'nt' else 'palmdoc_bench'
    bench = (args.build_dir / executable_name).resolve()
    if not bench.is_file():
        parser.error(f'Build palmdoc_bench first: {bench}')
    if not args.corpus.is_dir():
        parser.error(f'Generate the corpus first: {args.corpus}')
    cases = collect_cases(args.corpus)
    results = ROOT / 'results'
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='run-', dir=results))
    measure(bench, args.corpus, cases)
    rows = list(cases.values())
    write_report(out, rows, summarize(rows))
    print(out / 'REPORT.md')


if __name__ == '__main__':
    main()
