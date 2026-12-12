#!/usr/bin/env python3
"""Measure compression and decompression using palmdoc_bench."""

import argparse
import json
import math
import os
import statistics
import subprocess
import tempfile
from pathlib import Path
from typing import NotRequired, TypedDict

ROOT = Path(__file__).resolve().parent
OPERATIONS = ('compress-fast', 'compress-balanced', 'compress-best', 'decompress')


class Case(TypedDict):
    sample: str
    corpus: str
    operation: str
    input_bytes: int
    trial_ns: list[float]
    output_bytes: NotRequired[float]
    ns_per_call: NotRequired[float]
    mib_per_second: NotRequired[float]
    output_ratio: NotRequired[float]


class Aggregate(TypedDict):
    corpus: str
    operation: str
    output_ratio: float
    mib_per_second: float


def collect_cases(paths: list[Path], source: Path | None = None) -> dict[str, Case]:
    if not paths:
        raise ValueError('No input files')
    cases: dict[str, Case] = {}
    for path in paths:
        size = path.stat().st_size
        prefix, separator, _ = path.stem.partition('_')
        grouped = (source is None or path.parent == source) and separator and prefix[:2].isdigit()
        group = prefix if grouped else path.parent.name
        for operation in OPERATIONS:
            key = f'{operation}/{path.stem}'
            if key in cases:
                raise ValueError(f'Duplicate sample filename: {path.name}')
            cases[key] = {
                'sample': path.stem,
                'corpus': group,
                'operation': operation,
                'input_bytes': size,
                'trial_ns': [],
            }
    return cases


def measure(bench: Path, paths: list[Path], cases: dict[str, Case], rounds: int) -> None:
    command = [
        str(bench),
        *(str(path.absolute()) for path in paths),
        '--benchmark_format=json',
        '--benchmark_min_time=0.04s',
        '--benchmark_min_warmup_time=0.01',
    ]
    for round_number in range(1, rounds + 1):
        print(f'Round {round_number}/{rounds}', flush=True)
        result = subprocess.run(command, capture_output=True, timeout=600, check=False)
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
            if not (0 < elapsed < math.inf and 0 < output_size < math.inf):
                raise ValueError(f'Invalid timing or output size: {key}')

            if case['operation'] == 'decompress':
                expected_size = case['input_bytes']
            else:
                expected_size = case.get('output_bytes', output_size)
            if output_size != expected_size:
                raise ValueError(f'Inconsistent output size: {key}')

            case['output_bytes'] = output_size
            case['trial_ns'].append(elapsed)
        if remaining:
            raise ValueError(f'Incomplete results in round {round_number}')


def summarize(rows: list[Case]) -> list[Aggregate]:
    def throughput(size: int, ns: float) -> float:
        return size * 1e9 / ns / 1048576

    for row in rows:
        row['ns_per_call'] = statistics.median(row['trial_ns'])
        row['mib_per_second'] = throughput(row['input_bytes'], row['ns_per_call'])
        row['output_ratio'] = row['output_bytes'] / row['input_bytes']
    aggregate: list[Aggregate] = []
    for group in ['all', *sorted({row['corpus'] for row in rows})]:
        for operation in OPERATIONS:
            subset = [
                row for row in rows if row['operation'] == operation and (group == 'all' or row['corpus'] == group)
            ]
            raw_size = sum(row['input_bytes'] for row in subset)
            output_size = sum(row['output_bytes'] for row in subset)
            ns = sum(row['ns_per_call'] for row in subset)
            aggregate.append(
                {
                    'corpus': group,
                    'operation': operation,
                    'output_ratio': output_size / raw_size,
                    'mib_per_second': throughput(raw_size, ns),
                }
            )
    return aggregate


def write_report(out: Path, rows: list[Case], aggregate: list[Aggregate], rounds: int) -> None:
    lines = [
        '# PalmDOC benchmark',
        '',
        f'{rounds} run(s); throughput uses original bytes and per-sample median wall times.',
        'Setup is excluded; workspace is reused. Decode uses Best streams.',
        'Output ratio: compressed / original bytes.',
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


def run_benchmark(build_dir: Path, files: list[Path], corpus: Path | None, rounds: int) -> None:
    executable_name = 'palmdoc_bench.exe' if os.name == 'nt' else 'palmdoc_bench'
    bench = (build_dir / executable_name).resolve()
    corpus = corpus or ROOT / 'datasets/blocks'
    paths = files or sorted(corpus.rglob('*.raw'))
    cases = collect_cases(paths, None if files else corpus)
    measure(bench, paths, cases, rounds)
    rows = list(cases.values())
    aggregate = summarize(rows)

    results = ROOT / 'results'
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='run-', dir=results))
    write_report(out, rows, aggregate, rounds)
    print(out / 'REPORT.md')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, default=ROOT.parent / 'build/cpp-benchmark')
    parser.add_argument('--corpus', type=Path, help='scan .raw files when no explicit files are supplied')
    parser.add_argument('files', nargs='*', type=Path, help='input files; cannot be combined with --corpus')
    parser.add_argument('--rounds', type=int, default=3, help='number of runs (default: 3)')
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('--rounds must be positive')
    if args.files and args.corpus is not None:
        parser.error('use explicit files or --corpus, not both')
    run_benchmark(args.build_dir, args.files, args.corpus, args.rounds)


if __name__ == '__main__':
    main()
