from typing import Literal

import pytest

from palmdoc_lz77 import compress, compress_blocks, decompress


@pytest.mark.parametrize('level', ['fast', 'balanced', 'best'])
@pytest.mark.parametrize('size', [128, 4096, 8449])
def test_independent_records(size: int, level: Literal['fast', 'balanced', 'best']):
    data = bytearray(bytes(range(256)) * 33)
    blocks = [data[i : i + size] for i in range(0, len(data), size)]
    records = compress_blocks(data, size, level=level)
    assert records == [compress(block, level) for block in blocks]
    assert [decompress(record) for record in records] == blocks
    data.extend(b'!')


def test_defaults_and_empty():
    data = bytes(range(256)) * 33
    assert compress_blocks(data) == compress_blocks(data, 4096)
    assert compress_blocks(b'') == []


@pytest.mark.parametrize('size', [0, -1])
def test_invalid_block_size(size: int):
    with pytest.raises(ValueError):
        compress_blocks(b'', size)


def test_invalid_arguments():
    with pytest.raises(TypeError):
        compress_blocks(b'abc', 1.5)  # ty: ignore[invalid-argument-type]
    with pytest.raises(ValueError):
        compress_blocks(b'abc', level='unknown')  # ty: ignore[invalid-argument-type]
    with pytest.raises(BufferError):
        compress_blocks(memoryview(b'abcdef')[::2])
