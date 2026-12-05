"""Measure single-record Python calls on the shared corpus."""

from pathlib import Path

import pyperf

from palmdoc_lz77 import compress, decompress

CORPUS = Path(__file__).resolve().parents[3] / 'benchmarks/datasets/blocks'


def forward_corpus(command, args):
    command.extend(['--corpus', str(args.corpus)])


def main():
    runner = pyperf.Runner(add_cmdline_args=forward_corpus)
    runner.argparser.add_argument('--corpus', type=Path, default=CORPUS)
    args = runner.parse_args()
    paths = sorted(args.corpus.rglob('*.raw'))
    if not paths:
        runner.argparser.error(f'No .raw samples in {args.corpus}')

    for path in paths:
        data = path.read_bytes()
        runner.metadata['input_bytes'] = len(data)
        for level in ('fast', 'balanced', 'best'):
            packed = compress(data, level)
            if decompress(packed) != data:
                raise ValueError(f'Round trip failed for {path} ({level})')
            runner.bench_func(f'{level}/{path.stem}', compress, data, level)
        runner.bench_func(f'decompress/{path.stem}', decompress, packed)


if __name__ == '__main__':
    main()
