"""Regression tests for native object and instruction validation."""

import unittest
from struct import pack_into
from types import SimpleNamespace
from unittest.mock import patch

import amd64
import arm
import arm64
import i386
import loong64
import ppc64le
from elf import Object, Symbol, readonly_address
from native import ARM_WORD, LocalCalls, check_stack, stack_depths
from translate import render


class StackBoundsTest(unittest.TestCase):
    def check_store(self, instruction):
        _, _, (offset, width, _) = arm64.stack_instruction(instruction)
        body = {0: ('', None, True), 4: ('', None, True), 8: ('', None, True), 12: (None, None, False)}
        check_stack(body, {0: 16, 8: -16}, {4: (offset, width)}, 16)

    def test_full_width_stack_slot(self):
        self.check_store('str q0, [sp]')
        self.check_store('stp x0, x1, [sp]')
        self.check_store('str x0, [sp, #8]')

    def test_access_straddles_frame(self):
        for instruction in ('str q0, [sp, #8]', 'stp x0, x1, [sp, #8]'):
            with self.subTest(instruction=instruction), self.assertRaisesRegex(ValueError, 'outside native frame'):
                self.check_store(instruction)


class ControlFlowTest(unittest.TestCase):
    def test_reject_inconsistent_stack_depth(self):
        flow = {0: (0, (4, 8)), 4: (4, (8,)), 8: (0, ())}
        with self.assertRaisesRegex(ValueError, 'inconsistent native stack'):
            stack_depths(0, flow)

    def test_reject_unsupported_x86_returns(self):
        for data, instruction in ((b'\xc2\x08\x00', 'ret\t0x8'), (b'\xcf', 'iretd')):
            for backend, extra in ((amd64, ({}, {})), (i386, ({},))):
                with self.subTest(backend=backend.__name__, instruction=instruction):
                    obj = SimpleNamespace(sections=[SimpleNamespace(data=data)], relocations={})
                    symbol = SimpleNamespace(name='probe', section=0, offset=0, size=len(data))
                    with self.assertRaisesRegex(ValueError, 'unsupported .* instruction'):
                        backend.translate_function(obj, symbol, (), {0: (data, instruction)}, *extra)

    def test_loong64_zero_comparison_aliases_use_symbolic_branches(self):
        for encoding, mnemonic, operands in (
            ('600a0060', 'bltz', 'BLT R19, R0'),
            ('600a0064', 'bgez', 'BGE R19, R0'),
            ('13080060', 'bgtz', 'BLT R0, R19'),
            ('13080064', 'blez', 'BGE R0, R19'),
        ):
            code = bytes.fromhex(encoding + '000040032000004c')
            entry = Symbol('probe', 2, 1, 0, len(code))
            obj = SimpleNamespace(
                sections=[
                    SimpleNamespace(size=0),
                    SimpleNamespace(name='.text', data=code, size=len(code), flags=6, kind=1),
                ],
                symbols={'probe': entry},
                relocations={},
            )
            decoded = {
                'probe': {
                    0: (code[:4], f'{mnemonic}\t$r19, 8'),
                    4: (code[4:8], 'nop'),
                    8: (code[8:], 'ret'),
                }
            }
            with (
                self.subTest(mnemonic=mnemonic),
                patch.object(loong64, 'Object', return_value=obj),
                patch.object(loong64, 'read_bytes', return_value=decoded),
            ):
                [lines] = loong64.translate(None, None, {'probe': ()}, zig=None, constants={})
                self.assertIn(f'\t{operands}, L8', lines)
                self.assertIn('L8:', lines)


class LocalCallTest(unittest.TestCase):
    def setUp(self):
        self.entry = Symbol('entry', 2, 1, 0, 4)
        self.helper = Symbol('helper', 2, 2, 0, 4)
        text = SimpleNamespace(name='.text', size=4, kind=1, flags=6)
        obj = SimpleNamespace(
            sections=[SimpleNamespace(size=0), text, text],
            symbols={symbol.name: symbol for symbol in (self.entry, self.helper)},
        )
        self.calls = LocalCalls(obj, {'entry': ()})

    def test_same_offsets_in_different_sections(self):
        target = self.calls.resolve(self.entry, 2, 0)
        self.assertEqual(target, self.calls.resolve(self.entry, 2, 0))
        self.assertEqual(self.calls.pending[-1], (self.helper, target, None))
        self.calls.validate()

    def test_reject_external_or_interior_target(self):
        for section, offset in ((0, 0), (2, 2)):
            with (
                self.subTest(section=section, offset=offset),
                self.assertRaisesRegex(ValueError, 'local function entry'),
            ):
                self.calls.resolve(self.entry, section, offset)

    def test_reject_recursive_helpers(self):
        self.calls.resolve(self.entry, 2, 0)
        self.calls.resolve(self.helper, 1, 0)
        with self.assertRaisesRegex(ValueError, 'recursive native call chain'):
            self.calls.validate()

    def test_reject_missing_stack_arguments(self):
        target = self.calls.resolve(self.entry, 2, 0)
        self.calls.require_arguments(target, 16)
        self.calls.stack_calls.append((target, 8))
        with self.assertRaisesRegex(ValueError, 'does not provide stack arguments'):
            self.calls.validate()


class AMD64RegisterTest(unittest.TestCase):
    def translate(self, body):
        instructions = [
            ('55', 'push\trbp'),
            ('4889e5', 'mov\trbp, rsp'),
            ('4883e4f8', 'and\trsp, -0x8'),
            *body,
            ('4889ec', 'mov\trsp, rbp'),
            ('5d', 'pop\trbp'),
            ('c3', 'ret'),
        ]
        decoded = {}
        data = bytearray()
        for encoding, instruction in instructions:
            binary = bytes.fromhex(encoding)
            decoded[len(data)] = binary, instruction
            data.extend(binary)
        obj = SimpleNamespace(sections=[SimpleNamespace(data=data)], relocations={})
        symbol = Symbol('probe', 2, 0, 0, len(data))
        return amd64.translate_function(obj, symbol, ('arg',), decoded, {}, {})

    def test_r11_and_redundant_stack_alignment(self):
        lines = self.translate([('4c8d5f04', 'lea\tr11, [rdi + 0x4]'), ('4c89d8', 'mov\trax, r11')])
        self.assertEqual(lines[-2:], ['\tMOVQ AX, result+8(FP)', '\tRET'])

    def test_reject_live_stack_alignment_flags(self):
        with self.assertRaisesRegex(ValueError, 'AMD64 stack alignment flags'):
            self.translate([('480f44c7', 'cmove\trax, rdi')])


class ARMRelativeLiteralTest(unittest.TestCase):
    def translate(self, intervening):
        instructions = {
            0: (0xE59F2008, 'ldr\tr2, [pc, #0x8]'),
            4: intervening,
            8: (0xE08F2002, 'add\tr2, pc, r2'),
            12: (0xE12FFF1E, 'bx\tlr'),
        }
        code = b''.join(ARM_WORD.pack(word) for word, _ in instructions.values()) + ARM_WORD.pack(0)
        entry = Symbol('entry', 2, 1, 0, len(code))
        table = Symbol('table', 1, 2, 0, 4)
        obj = SimpleNamespace(
            sections=[
                SimpleNamespace(size=0),
                SimpleNamespace(name='.text', data=code, size=len(code), flags=6, kind=1),
                SimpleNamespace(name='.rodata', data=b'abcd', size=4, flags=2, kind=1, alignment=4),
            ],
            arm_mappings={1: {0: '$a', 16: '$d'}},
            relocations={1: {16: (3, table, None)}},
            relocated_sections={1},
            symbols={'entry': entry},
        )
        return arm.translate_function(obj, entry, '·entry', (), instructions, {}, {}, LocalCalls(obj, {'entry': ()}))

    def test_relative_literal_with_pc_add(self):
        lines = self.translate((0xE1A00000, 'nop'))
        self.assertIn('\tMOVW $pdlz77_const_0<>(SB), R2', lines)

    def test_reject_read_before_pc_add(self):
        with self.assertRaisesRegex(ValueError, 'used before PC-relative ADD'):
            self.translate((0xE0811002, 'add\tr1, r1, r2'))


class PPC64RegisterTest(unittest.TestCase):
    def test_remap_move_and_keep_immediate(self):
        self.assertEqual(ppc64le.remap_g_register(0x7FC3F378, 'mr\t3, 30', 29), 0x7FA3EB78)
        self.assertEqual(ppc64le.remap_g_register(0x3864001E, 'addi\t3, 4, 30', 29), 0x3864001E)


class ARM64ContractTest(unittest.TestCase):
    def translate(self, destination, leaf_code=(0xD65F03C0, 'ret')):
        entry = Symbol('entry', 2, 1, 0, 4)
        helper = Symbol('helper', 2, 1, 4, 8)
        leaf = Symbol('leaf', 2, 1, 12, 8)
        decoded = {
            'entry': {0: (0x14000000, 'b\t0x0')},
            'helper': {4: (0x94000002, 'bl\t0xc'), 8: (0xD65F03C0, 'ret')},
            'leaf': {12: leaf_code, 16: (0xD65F03C0, 'ret')},
        }
        data = b''.join(ARM_WORD.pack(word) for function in decoded.values() for word, _ in function.values())
        obj = SimpleNamespace(
            sections=[
                SimpleNamespace(size=0, flags=0, kind=0),
                SimpleNamespace(name='.text', data=data, size=len(data), kind=1, flags=6),
            ],
            rel_sections=set(),
            relocations={1: {0: (282, destination, 0)}},
            symbols={symbol.name: symbol for symbol in (entry, helper, leaf)},
        )
        with patch.object(arm64, 'Object', return_value=obj), patch.object(arm64, 'read_words', return_value=decoded):
            path = SimpleNamespace(parent=None)
            return arm64.translate(path, 'objdump', {'entry': ('arg',)}, zig='zig', constants={})

    def test_relocated_tail_branch_and_same_section_call(self):
        entry, helper, leaf = self.translate(Symbol('helper', 2, 1, 4, 8))
        self.assertEqual(entry[-3:], ['\tCALL pdlz77_helper_0<>(SB)', '\tMOVD R0, result+8(FP)', '\tRET'])
        self.assertEqual(helper[-2:], ['\tCALL pdlz77_helper_1<>(SB)', '\tRET'])
        self.assertEqual(leaf[-1], '\tRET')

    def test_reject_undefined_call_target(self):
        with self.assertRaisesRegex(ValueError, 'does not target a local function entry: external'):
            self.translate(Symbol('external', 2, 0, 0, 0))

    def test_reject_recursive_call(self):
        with self.assertRaisesRegex(ValueError, 'recursive ARM64 call chain'):
            self.translate(Symbol('helper', 2, 1, 4, 8), (0x17FFFFFE, 'b\t0x4'))

    def test_reject_instructions_outside_abi(self):
        helper = Symbol('helper', 2, 1, 4, 8)
        for word, asm, error in (
            (0xD61F0000, 'br\tx0', 'outside the supported ARM64 subset'),
            (0xD4000001, 'svc\t#0', 'outside the supported ARM64 subset'),
            (0x04A10000, 'add\tz0.s, z0.s, z1.s', 'outside the supported ARM64 subset'),
            (0x91000380, 'mov\tx0, x28', 'reserved Go register'),
            (0xF94003E0, 'ldr\tx0, [sp]', 'stack access outside native frame'),
        ):
            with self.subTest(asm=asm), self.assertRaisesRegex(ValueError, error):
                self.translate(helper, (word, asm))

    def test_floating_point_and_neon_reduction(self):
        helper = Symbol('helper', 2, 1, 4, 8)
        for word, asm in (
            (0x1E612800, 'fadd\td0, d0, d1'),
            (0x4E22D420, 'fadd\tv0.4s, v1.4s, v2.4s'),
            (0x1EE12800, 'fadd\th0, h0, h1'),
            (0x4E421420, 'fadd\tv0.8h, v1.8h, v2.8h'),
            (0x6E303800, 'uaddlv\th0, v0.16b'),
            (0x0E023C00, 'umov\tw0, v0.h[0]'),
            (0x1E212000, 'fcmp\ts0, s1'),
            (0x9E780009, 'fcvtzs\tx9, d0'),
        ):
            with self.subTest(asm=asm):
                _, _, leaf = self.translate(helper, (word, asm))
                self.assertIn(f'\tWORD ${word:#010x}', leaf)
        self.assertEqual(arm64.register_access('fcvtzs', 'x9, d0', 9), (False, True))
        self.assertEqual(arm64.register_access('scvtf', 'd0, x9', 9), (True, False))
        self.assertEqual(arm64.register_access('fmov', 'x9, v0.d[1]', 9), (False, True))

    def test_constant_page_must_not_escape(self):
        instructions = {0: ('adrp', 'x9, 0x0'), 4: ('ldr', 'd0, [x9]'), 8: ('mov', 'x0, x9')}
        flow = {0: (0, (4,)), 4: (0, (8,)), 8: (0, ())}
        with self.assertRaisesRegex(ValueError, 'constant page register reused'):
            arm64.check_constant_pair(0, 4, 9, instructions, flow, set())
        with self.assertRaisesRegex(ValueError, 'control flow crosses ARM64 constant pair'):
            arm64.check_constant_pair(0, 4, 9, instructions, flow, {4})
        instructions[8] = 'mov', 'x9, x0'
        arm64.check_constant_pair(0, 4, 9, instructions, flow, set())


class ARM64ReadOnlyDataTest(unittest.TestCase):
    def translate(self, consumer, kind, *, addend=3, data_relocated=False):
        instructions = ((0x90000009, 'adrp\tx9, 0x0'), consumer, (0xD65F03C0, 'ret'))
        code = b''.join(ARM_WORD.pack(word) for word, _ in instructions)
        entry = Symbol('entry', 2, 1, 0, len(code))
        section = Symbol('', 3, 2, 0, 0)
        symbol = Symbol('table', 1, 2, 1, 12)
        obj = SimpleNamespace(
            sections=[
                None,
                SimpleNamespace(name='.text', kind=1, flags=6, data=code),
                SimpleNamespace(name='.rodata', kind=1, flags=2, alignment=4, data=b'abcdefghijklm'),
            ],
            symbols={'entry': entry},
            relocations={1: {0: (275, section, 4), 4: (kind, symbol, addend)}},
            rel_sections=set(),
            relocated_sections={2} if data_relocated else set(),
        )
        constants = {}
        decoded = {i * 4: instruction for i, instruction in enumerate(instructions)}
        function = arm64.translate_function(obj, entry, '·entry', (), decoded, constants, {}, None)
        return render('arm64', constants, [function])

    def test_data_address_with_symbol_addend_and_different_destination(self):
        output = self.translate((0x91000120, 'add\tx0, x9, #0x0'), 277)
        self.assertIn('MOVD $pdlz77_const_0<>+4(SB), R0', output)
        self.assertIn('DATA pdlz77_const_0<>+12(SB)/1, $0x6d', output)
        self.assertIn('RODATA|NOPTR, $13', output)

    def test_ordinary_read_only_load(self):
        output = self.translate((0x39400120, 'ldrb\tw0, [x9]'), 278)
        self.assertIn('MOVD $pdlz77_const_0<>+4(SB), R9', output)

    def test_reject_mismatched_relocation_and_relocated_data(self):
        consumer = (0x91000120, 'add\tx0, x9, #0x0')
        with self.assertRaisesRegex(ValueError, 'unpaired constant relocation'):
            self.translate(consumer, 277, addend=5)
        with self.assertRaisesRegex(ValueError, 'expected unrelocated read-only'):
            self.translate(consumer, 277, data_relocated=True)


class ELFHeaderTest(unittest.TestCase):
    def test_malformed_headers(self):
        ident = b'\x7fELF\x02\x01\x01'
        truncated = SimpleNamespace(read_bytes=lambda: ident)
        with self.assertRaisesRegex(ValueError, 'truncated ELF header'):
            Object(truncated, 183)

        header = bytearray(64)
        header[: len(ident)] = ident
        pack_into('<HH', header, 16, 1, 183)
        malformed = SimpleNamespace(read_bytes=lambda: bytes(header))
        with self.assertRaisesRegex(ValueError, 'invalid ELF section table'):
            Object(malformed, 183)


class ReadOnlySectionTest(unittest.TestCase):
    def test_section_identity_and_alignment(self):
        section = SimpleNamespace(name='.rodata', kind=1, flags=2, alignment=1, data=b'x')
        obj = SimpleNamespace(sections=[None, section, section], relocated_sections=set())
        constants = {}
        first = Symbol('first', 1, 1, 0, 1)
        second = Symbol('second', 1, 2, 0, 1)
        self.assertEqual(readonly_address(obj, first, 0, constants, min_alignment=2), 'pdlz77_const_0<>(SB)')
        self.assertEqual(readonly_address(obj, second, 0, constants, min_alignment=2), 'pdlz77_const_1<>(SB)')
        self.assertIn('DATA pdlz77_const_0<>+0(SB)/2, $0x7800', render('s390x', constants, []))

    def test_reject_writable_and_overaligned_sections(self):
        symbol = Symbol('table', 1, 1, 0, 1)
        section = SimpleNamespace(name='.rodata', kind=1, flags=3, alignment=16, data=b'x')
        obj = SimpleNamespace(sections=[None, section], relocated_sections=set())
        with self.assertRaisesRegex(ValueError, 'expected unrelocated read-only'):
            readonly_address(obj, symbol, 0, {})
        section.flags = 2
        with self.assertRaisesRegex(ValueError, 'unsupported data alignment'):
            readonly_address(obj, symbol, 0, {}, max_alignment=8)


if __name__ == '__main__':
    unittest.main()
