#!/usr/bin/env python3
"""Rebuild the benchmark source files from upstream texts and data."""

import csv
from io import BytesIO, StringIO
import json
import re
from pathlib import Path
import struct
from zipfile import ZipFile

import httpx
from icu import Transliterator

ENGLISH_WORKS = (
    (
        'https://github.com/GITenberg/Pride-and-Prejudice_1342/raw/master/1342-0.txt',
        r'^Chapter (\d+)\s*$',
        {'1': 'pride-01', '3': 'pride-03'},
    ),
    (
        'https://github.com/GITenberg/The-King-James-Version-of-the-Bible_10/raw/master/10.txt',
        r'^([1-6]):1 (?=.)',
        {'1': 'genesis-01', '5': 'genesis-05'},
    ),
    (
        'https://github.com/GITenberg/Alice-s-Adventures-in-Wonderland_11/raw/master/11-0.txt',
        r'^CHAPTER ([IVXLCDM]+)\. .+$',
        {'V': 'alice-chapter-05', 'VII': 'alice-chapter-07', 'X': 'alice-chapter-10'},
    ),
)
CHINESE_REVISIONS = {
    'three-kingdoms-25': 2567988,
    'three-kingdoms-75': 2568039,
    'water-margin-01': 11184025,
    'water-margin-10': 11243017,
    'journey-west-20': 1455569,
    'journey-west-80': 1808715,
    'red-chamber-35': 2114128,
    'red-chamber-50': 2626924,
}


def download(client, url):
    print(f'Downloading {url}', flush=True)
    return client.get(url).raise_for_status().content


def english_chapters(client):
    for url, pattern, names in ENGLISH_WORKS:
        is_genesis = names.get('1') == 'genesis-01'
        text = download(client, url).decode('utf-8-sig').replace('\r\n', '\n')
        if is_genesis:
            text = text.split('The First Book of Moses:  Called Genesis', 1)[1]
        headings = list(re.finditer(pattern, text, re.M))
        selected = set()
        for heading, following in zip(headings, headings[1:]):
            number = heading[1]
            if number not in names or number in selected:
                continue
            name = names[number]
            selected.add(number)
            start = heading.start() if is_genesis else heading.end()
            title = f'Genesis {number}' if is_genesis else heading[0].strip()
            body = text[start : following.start()].strip()
            paragraphs = [' '.join(part.split()) for part in re.split(r'\n\s*\n', body)]
            yield dict(name=name, title=title, source=url, paragraphs=paragraphs)
        if selected != names.keys():
            raise ValueError(f'Missing chapters in {url}')


def chinese_chapters(client):
    converter = Transliterator.createInstance('Traditional-Simplified')
    titles = {'three-kingdoms': '三国演义', 'water-margin': '水浒传', 'journey-west': '西游记', 'red-chamber': '红楼梦'}
    for name, revision in CHINESE_REVISIONS.items():
        work, number = name.rsplit('-', 1)
        url = f'https://zh.wikisource.org/w/index.php?oldid={revision}'
        text = download(client, url + '&action=raw').decode('utf-8-sig')
        text = re.sub(r'<!--.*?-->|<ref\b[^>]*?(?:/>|>.*?</ref>)', '', text, flags=re.S)
        if work == 'red-chamber':
            text = text.split('----', 1)[1]
        text = re.split(r'^==[^\n]*(?:註釋|注釋)|^----', text, maxsplit=1, flags=re.M)[0]
        text = re.sub(r'-\{([^{}]*)\}-', r'\1', text)
        for _ in range(3):
            text = re.sub(r'\{\{[^{}]*\}\}', '', text)
        text = re.sub(r'\[\[([^\[\]]*)\]\]', lambda match: match[1].split('|')[-1], text)
        text = re.sub(r'<[^>]+>', '', text)
        lines = [line.strip().lstrip(':').strip() for line in text.splitlines()]
        body = '\n'.join(line for line in lines if line and not line.startswith(chr(39) * 3))
        simplified = converter.transliterate(body)
        yield dict(name=name, title=f'{titles[work]} 第{int(number)}回', source=url, paragraphs=simplified.splitlines())


def fetch_sources(client, output):
    for filename, records in [('english.json', english_chapters(client)), ('chinese.json', chinese_chapters(client))]:
        chapters = list(records)
        (output / filename).write_text(json.dumps(chapters, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        print(f'Wrote {filename} ({len(chapters)} chapters)', flush=True)

    misc = output / 'misc'
    misc.mkdir(exist_ok=True)
    sources = {
        'c-source.dat': 'https://github.com/torvalds/linux/raw/v6.12/lib/rbtree.c',
        'plain-text.dat': 'https://github.com/gcc-mirror/gcc/raw/releases/gcc-4.2.4/COPYING',
        'csv-table.dat': 'https://github.com/allisonhorst/palmerpenguins/raw/8957207b78d6ccd1b4654a9dd9c9041b657478ab/inst/extdata/penguins.csv',
    }
    for name, url in sources.items():
        (misc / name).write_bytes(download(client, url))

    archive = download(client, 'https://archive.ics.uci.edu/static/public/9/auto+mpg.zip')
    with ZipFile(BytesIO(archive)) as sources:
        (misc / 'json-records.dat').write_bytes(auto_mpg_json(sources.read('auto-mpg.data')))

    (misc / 'f64-matrix.dat').write_bytes(penguins_npy((misc / 'csv-table.dat').read_bytes()))
    print('Wrote 5 files to misc/', flush=True)


def auto_mpg_json(data):
    origins = {'1': 'USA', '2': 'Europe', '3': 'Japan'}
    rows = []
    for line in data.decode('ascii').splitlines():
        mpg, cylinders, displacement, horsepower, weight, acceleration, year, origin, name = line.split(maxsplit=8)
        rows.append(
            dict(
                name=name.strip('"'),
                miles_per_gallon=float(mpg),
                cylinders=int(cylinders),
                displacement=float(displacement),
                horsepower=None if horsepower == '?' else float(horsepower),
                weight_in_lbs=float(weight),
                acceleration=float(acceleration),
                model_year=1900 + int(year),
                origin=origins[origin],
            )
        )
    return (json.dumps(rows, indent=2) + '\n').encode('utf-8')


def penguins_npy(data):
    """Rebuild the archived little-endian float64 matrix using only the CSV."""
    columns = (
        'bill_length_mm',
        'bill_depth_mm',
        'flipper_length_mm',
        'body_mass_g',
        'year',
    )
    rows = list(csv.DictReader(StringIO(data.decode('utf-8'))))
    header = str(dict(descr='<f8', fortran_order=False, shape=(len(rows), len(columns))))
    padding = (-(10 + len(header) + 1)) % 64
    header = (header + ' ' * padding + '\n').encode('ascii')
    rebuilt = bytearray(b'\x93NUMPY\x01\x00' + struct.pack('<H', len(header)) + header)
    for row in rows:
        for column in columns:
            value = row[column]
            # Fix the NaN payload so missing values rebuild byte-for-byte.
            rebuilt.extend(bytes.fromhex('000000000000f87f') if value == 'NA' else struct.pack('<d', float(value)))
    return bytes(rebuilt)


def main():
    output = Path.cwd()
    with httpx.Client(http2=True, follow_redirects=True, timeout=30, headers={'User-Agent': 'curl/8.23.0'}) as client:
        fetch_sources(client, output)
    print(f'Corpus sources ready in {output}')


if __name__ == '__main__':
    main()
