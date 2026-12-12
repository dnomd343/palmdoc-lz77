#!/usr/bin/env python3
"""Build all benchmark corpora from local sources and deterministic generators."""

import argparse
from html import escape
import json
from pathlib import Path

RAW = Path(__file__).resolve().parent / 'raw'
SIZE = 4096


def random_bytes(size, alphabet=256):
    """SplitMix64, one low byte per output word, fixed initial state."""
    SEED = 34326
    MASK = (1 << 64) - 1
    result = bytearray()
    state = SEED
    for _ in range(size):
        state = (state + 0x9E3779B97F4A7C15) & MASK
        word = state
        word = ((word ^ (word >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        word = ((word ^ (word >> 27)) * 0x94D049BB133111EB) & MASK
        word ^= word >> 31
        result.append(word % alphabet)
    return bytes(result)


def high_bytes():
    return bytes(value + 128 for value in random_bytes(SIZE, 128))


def match_samples(dense=False):
    """Probe the same match boundaries on sparse or dense backgrounds."""
    background = b'z' * SIZE if dense else high_bytes()
    prefix = 'dense-' if dense else ''
    # Marker sequences cannot occur in the background. Different following bytes
    # stop matches at the requested length; 2048 lies outside the reference window.
    for length in (3, 10) if dense else ():
        data = bytearray(background)
        for index, offset in enumerate(range(0, SIZE - 12, 64)):
            data[offset : offset + length] = b'ABCDEFGHIJK'[:length]
            data[offset + length] = 128 + index
        yield f'{prefix}length-{length}', bytes(data)
    for distance in (2047, 2048):
        data = bytearray(background)
        for offset in (0, distance):
            data[offset : offset + 10] = b'ABCDEFGHIJ'
        data[10], data[distance + 10] = 128, 129
        yield f'{prefix}distance-{distance}', bytes(data)


def repetitive_samples():
    yield 'repeat-zero', bytes(SIZE)
    yield 'repeat-high-byte', b'\xff' * SIZE
    yield 'period-64', random_bytes(64) * (SIZE // 64)
    tile = '<p>春风又绿江南岸，明月何时照我还。</p>'.encode('utf-8')
    yield 'sentence-utf8', (tile * ((SIZE + len(tile) - 1) // len(tile)))[:SIZE]
    yield from match_samples(dense=True)


def irregular_samples():
    yield from match_samples()

    tile = random_bytes(256)
    for changes in (1, 8):
        data = bytearray(tile * (SIZE // len(tile)))
        for block in range(SIZE // len(tile)):
            for index in range(changes):
                offset = block * len(tile) + (index * 73 + block * 19) % len(tile)
                data[offset] ^= block + 1
        yield f'near-repeat-{changes}', bytes(data)

    yield 'random-bytes', random_bytes(SIZE)
    # Rejection sampling keeps the 95 printable ASCII characters uniform.
    printable = bytes(32 + value % 95 for value in random_bytes(SIZE * 2) if value < 190)[:SIZE]
    yield 'random-ascii', printable

    high = high_bytes()
    for length in (7, 8, 9):
        data = bytearray()
        offset = 0
        while len(data) < SIZE:
            data.extend(high[offset : offset + length])
            data.extend(b' abcd ')
            offset += length
        yield f'literal-run-{length}', bytes(data[:SIZE])


def save_blocks(out, group, name, data, indexes=(0,)):
    name_without_extension = name.removesuffix('.dat')
    stem = f'{group}_{name_without_extension}'
    for part, index in enumerate(indexes):
        start = index * SIZE
        block = data[start : start + SIZE]
        if not block:
            raise ValueError(f'Missing block {index} in {name}')
        sample = f'{stem}_{part}' if len(indexes) > 1 else stem
        (out / f'{sample}.raw').write_bytes(block)


def build_special(out, group, samples):
    for name, data in samples:
        if len(data) != SIZE:
            raise RuntimeError(f'Unexpected sample size: {name}')
        save_blocks(out, group, name, data)


def render_html(chapter):
    paragraphs = [chapter['title'], *chapter['paragraphs']]
    return ''.join(f'<p>{escape(text, quote=False)}</p>' for text in paragraphs).encode('utf-8')


def build_text(out, group, source):
    chapters = json.loads(source.read_bytes())
    filenames = set()
    for chapter in chapters:
        filename = chapter['name']
        if filename in filenames:
            raise ValueError(f'Duplicate chapter filename: {filename}')
        filenames.add(filename)
        save_blocks(out, group, filename, render_html(chapter))


def build_misc(out, group):
    for filename in ('c-source.dat', 'plain-text.dat', 'json-records.dat', 'csv-table.dat', 'f64-matrix.dat'):
        data = (RAW / 'misc' / filename).read_bytes()
        count = len(data) // SIZE
        if count < 2:
            raise ValueError(f'{filename} needs at least two complete blocks')
        save_blocks(out, group, filename, data, range(count - 2, count))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=RAW.parent / 'blocks')
    output = parser.parse_args().output
    output.mkdir(parents=True, exist_ok=True)
    build_text(output, '01-chinese', RAW / 'chinese.json')
    build_text(output, '02-english', RAW / 'english.json')
    build_misc(output, '03-misc-data')
    build_special(output, '04-repetitive', repetitive_samples())
    build_special(output, '05-irregular', irregular_samples())


if __name__ == '__main__':
    main()
