import pytest

from palmdoc_lz77 import compress, decompress


def test_tokens():
    assert decompress(data=b'\x02ab\x80\x10\xc3') == b'ababa C'
    assert decompress(b'') == b''


def test_round_trip():
    record = bytes(range(256)) * 16
    for level in ('fast', 'balanced', 'best'):
        encoded = bytearray(compress(record, level))
        assert decompress(encoded) == record
        with memoryview(encoded) as view:
            assert decompress(view) == record
        encoded.extend(b'!')


@pytest.mark.parametrize('record', [b'\x02a', b'\x80', b'a\x80\x00', b'a\x80\x10'])
def test_invalid_records(record: bytes):
    data = bytearray(record)
    with pytest.raises(ValueError):
        decompress(data)
    data.extend(b'!')


def test_buffer_signature():
    doc = decompress.__doc__
    assert doc is not None
    assert 'data: collections.abc.Buffer' in doc
    with pytest.raises(TypeError):
        decompress('text')  # ty: ignore[invalid-argument-type]
    with pytest.raises(BufferError):
        decompress(memoryview(b'abcdef')[::2])
