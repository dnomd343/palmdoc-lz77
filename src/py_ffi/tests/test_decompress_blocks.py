import pytest

from palmdoc_lz77 import compress_blocks, decompress_blocks


def test_round_trip_across_utf8_boundary():
    text = 'a中文'
    records = compress_blocks(text.encode(), 2)
    data = b'HEAD'
    ranges = []
    for record in records:
        ranges.append((len(data), len(data) + len(record)))
        data += record + b'TAIL'
    assert decompress_blocks(data, ranges).decode() == text
    assert decompress_blocks(data, [(0, 0)]) == b''
    assert decompress_blocks(data, []) == b''


def test_range_order():
    assert decompress_blocks(b'ab', [(1, 2), (0, 1), (1, 2)]) == b'bab'


@pytest.mark.parametrize('ranges', [[(-1, 0)], [(0, 3)], [(1, 0)], [(0, 2**128)]])
def test_invalid_ranges(ranges: list[tuple[int, int]]):
    with pytest.raises(ValueError):
        decompress_blocks(b'ab', ranges)


@pytest.mark.parametrize('ranges', [((0, 1),), [[0, 1]], [(0, '1')], [(0,)]])
def test_invalid_range_types(ranges):
    with pytest.raises(TypeError):
        decompress_blocks(b'a', ranges)


def test_records_do_not_share_history():
    with pytest.raises(ValueError):
        decompress_blocks(b'a\x80\x08', [(0, 1), (1, 3)])
