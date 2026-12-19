"""Check Go directive widths and target byte order."""

import unittest

from mnemonics import byte_order, compact, pack_bytes
from translate import render


class EncodingTest(unittest.TestCase):
    def test_instruction_packing(self):
        cases = (
            ('386', ('LONG $0x04030201', 'WORD $0x0605', 'BYTE $0x07'), '\tF $0x4030201', '\tW $0x605', '\tY $0x7'),
            ('arm', ('WORD $0x04030201',), '\tW $0x4030201'),
            ('s390x', ('BYTE $0x01', 'WORD $0x02030405'), '\tW $0x1020304', '\tY $0x5'),
        )
        for arch, raw, *expected in cases:
            with self.subTest(arch=arch):
                self.assertEqual(list(compact(raw, arch)), expected)

    def test_constant_byte_order(self):
        constants = {bytes.fromhex('01020304'): 'pdlz77_const_0'}
        self.assertIn('$0x4030201', render('amd64', constants, []))
        self.assertIn('$0x1020304', render('s390x', constants, []))

    def test_reject_partial_fixed_width_instruction(self):
        with self.assertRaisesRegex(ValueError, 'machine-code bytes cannot be packed'):
            list(pack_bytes(b'\x00\x00', {'WORD': 4}, byte_order('arm64')))


if __name__ == '__main__':
    unittest.main()
