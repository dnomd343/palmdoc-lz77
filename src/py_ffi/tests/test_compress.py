import array
import random
from concurrent.futures import ThreadPoolExecutor
from typing import Literal

import pytest

from palmdoc_lz77 import compress

LEVELS: tuple[Literal['fast', 'balanced', 'best'], ...] = ('fast', 'balanced', 'best')


def decode_record(data):
    """Decode a raw PalmDOC record using the format's token rules."""
    decoded = bytearray()
    tokens = iter(data)
    for token in tokens:
        if 1 <= token <= 8:
            decoded.extend(next(tokens) for _ in range(token))
        elif token < 0x80:
            decoded.append(token)
        elif token < 0xC0:
            reference = (token << 8) | next(tokens)
            distance = (reference >> 3) & 0x7FF
            if not 1 <= distance <= len(decoded):
                raise ValueError('Invalid PalmDOC backreference')
            for _ in range((reference & 7) + 3):
                decoded.append(decoded[-distance])
        else:
            decoded.extend((0x20, token ^ 0x80))
    return bytes(decoded)


@pytest.mark.parametrize('level', LEVELS)
@pytest.mark.parametrize(
    'record',
    [b'', b'x', b' a repeated phrase ' * 215, bytes(range(256)) * 16, random.Random(42).randbytes(4096)],
    ids=['empty', 'single', 'text', 'all-bytes', 'random'],
)
def test_levels_and_buffers(record: bytes, level: Literal['fast', 'balanced', 'best']):
    assert compress(record) == compress(record, level='balanced')
    expected = compress(record, level)
    assert decode_record(expected) == record
    for value in (
        record,
        bytearray(record),
        memoryview(record),
        memoryview(bytearray(record)),
        array.array('B', record),
    ):
        assert compress(value, level=level) == expected
        assert bytes(value) == record
        if isinstance(value, bytearray):
            value.extend(b'!')  # The buffer export was released.
    with pytest.raises(BufferError):
        compress(memoryview(b'abcdef')[::2], level)


@pytest.mark.parametrize('data', [b'', b'some text', b'mutable'])
@pytest.mark.parametrize(
    ('level', 'error'),
    [
        ('', ValueError),
        ('FAST', ValueError),
        ('unknown', ValueError),
        (None, TypeError),
        (0, TypeError),
        (b'fast', TypeError),
        (['best'], TypeError),
    ],
)
def test_invalid_levels(data: bytes, level, error):
    mutable = bytearray(data)
    for value in (data, mutable):
        with pytest.raises(error):
            compress(value, level)
    mutable.extend(b'!')  # Error paths must also release the buffer.


def test_empty():
    for value in (b'', bytearray(), memoryview(b'')):
        result = compress(value)
        assert type(result) is bytes
        assert result == b''


def test_rejects_non_buffers():
    for value in ('text', [1, 2, 3], None):
        with pytest.raises(TypeError):
            compress(value)  # ty: ignore[invalid-argument-type]


def test_buffer_inputs():
    mutable = bytearray(bytes(range(256)) * 16)
    values = (
        mutable,
        memoryview(bytes(mutable)),
        memoryview(mutable),
        memoryview(mutable)[1:100],
        memoryview(mutable).cast('B', shape=[64, 64]),
        array.array('I', [0, 1, 2, 0xFFFFFFFF]),
    )
    for value in values:
        original = bytes(value)
        result = compress(data=value)
        assert type(result) is bytes
        assert result == compress(original)
        assert decode_record(result) == original
        assert bytes(value) == original


def test_releases_buffer_export():
    for value in (bytearray(), bytearray(b'some text')):
        original = bytes(value)
        compress(value)
        value.extend(b'!')
        assert value == original + b'!'


def test_rejects_noncontiguous_buffers():
    value = bytearray(b'abcdef')
    for step in (2, -1):
        with memoryview(value)[::step] as view, pytest.raises(BufferError):
            compress(view)
    value.extend(b'!')
    assert value == b'abcdef!'


def test_buffer_signature():
    doc = compress.__doc__
    assert doc is not None
    assert 'data: collections.abc.Buffer' in doc


def test_round_trip():
    records = (
        b'x',
        b' the quick brown fox ' * 50,
        bytes(range(256)) * 16,
        b'a' * 4096,
        random.Random(0).randbytes(4096),
    )
    for record in records:
        result = compress(data=record)
        assert type(result) is bytes
        assert decode_record(result) == record


def test_concurrent_calls():
    records = [bytearray(bytes([i]) * 4096 + bytes(range(i))) for i in range(1, 9)]
    originals = [bytes(record) for record in records]
    jobs = [(record, level) for record in records for level in LEVELS]
    expected = [compress(record, level) for record, level in jobs]
    with ThreadPoolExecutor(max_workers=4) as executor:
        actual = list(executor.map(lambda job: compress(*job), jobs * 8))
    assert actual == expected * 8
    assert records == originals
    for record in records:
        record.extend(b'!')
