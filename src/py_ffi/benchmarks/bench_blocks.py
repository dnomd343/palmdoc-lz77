"""Compare Python loops and batch calls using the shared native benchmark corpus.

Setup and correctness checks are outside timing. Both paths include output
allocation; decompression returns one joined bytes value. Loop inputs are
pre-sliced, so their slicing cost is excluded. Timings are per complete batch.
"""

from functools import partial
from pathlib import Path
from typing import Literal

import pyperf

from palmdoc_lz77 import compress, compress_blocks, decompress, decompress_blocks

DEFAULT_CORPUS = Path(__file__).resolve().parents[3] / 'benchmarks/datasets/blocks'


def load_corpus(source: Path) -> dict[str, bytes]:
    groups: dict[str, list[bytes]] = {}
    for path in sorted(source.rglob('*.raw')):
        data = path.read_bytes()
        if not data:
            raise ValueError(f'Empty sample: {path}')
        group = path.stem.split('_', 1)[0]
        groups.setdefault(group, []).append(data)
    if not groups:
        raise ValueError(f'No .raw samples in {source}; generate the corpus or pass --corpus PATH')
    return {group: b''.join(samples) for group, samples in groups.items()}


def add_worker_args(command, args):
    # pyperf starts fresh interpreters; forward custom options to every worker.
    command.extend(['--corpus', str(args.corpus), '--blocks', *map(str, args.blocks)])
    if args.group is not None:
        command.extend(['--group', args.group])


def measure_compression(
    runner, name: str, data: bytes, blocks: list[bytes], level: Literal['fast', 'balanced', 'best']
):
    def loop():
        return [compress(block, level) for block in blocks]

    batch = partial(compress_blocks, data, level=level)
    assert loop() == batch()
    runner.bench_func(f'{name}/{level}/loop', loop)
    runner.bench_func(f'{name}/{level}/batch', batch)


def measure_decompression(runner, name: str, data: bytes, blocks: list[bytes]):
    records = [compress(block, 'best') for block in blocks]
    encoded = b''.join(records)
    ranges = []
    end = 0
    for record in records:
        start, end = end, end + len(record)
        ranges.append((start, end))

    def loop():
        return b''.join(decompress(record) for record in records)

    batch = partial(decompress_blocks, encoded, ranges)
    assert loop() == batch() == data
    runner.bench_func(f'{name}/decompress/loop', loop)
    runner.bench_func(f'{name}/decompress/batch', batch)


def main():
    runner = pyperf.Runner(add_cmdline_args=add_worker_args)
    runner.argparser.add_argument(
        '--corpus', type=Path, default=DEFAULT_CORPUS, help='Directory of shared .raw samples'
    )
    runner.argparser.add_argument('--blocks', type=int, nargs='+', default=[1, 64, 256], help='Numbers of 4 KiB blocks')
    runner.argparser.add_argument('--group', help='Measure only this corpus group, e.g. 01-chinese')
    args = runner.parse_args()
    if any(count <= 0 for count in args.blocks):
        runner.argparser.error('--blocks values must be positive')
    try:
        corpus = load_corpus(args.corpus)
    except (OSError, ValueError) as error:
        runner.argparser.error(str(error))
    if args.group is not None:
        if args.group not in corpus:
            runner.argparser.error(f'Unknown group: {args.group}; available: {', '.join(corpus)}')
        corpus = {args.group: corpus[args.group]}
    runner.metadata['block_size'] = 4096
    runner.metadata['description'] = 'Loop vs batch; preparation excluded, output allocation included'
    for group, samples in corpus.items():
        for count in dict.fromkeys(args.blocks):
            # Some samples are short. Join and repeat before splitting so both
            # paths receive the same complete 4 KiB blocks.
            size = count * 4096
            data = (samples * ((size + len(samples) - 1) // len(samples)))[:size]
            blocks = [data[i : i + 4096] for i in range(0, size, 4096)]
            runner.metadata['input_bytes'] = size
            name = f'{group}/{count}'
            for level in ('fast', 'balanced', 'best'):
                measure_compression(runner, name, data, blocks, level)
            measure_decompression(runner, name, data, blocks)


if __name__ == '__main__':
    main()
