"""Map a relocation-free PPC64LE leaf function to Go's frame."""

import re
import struct

from elf import Object
from native import read_bytes


def translate(path, objdump, entries):
    obj = Object(path, 21)
    decoded = read_bytes(objdump, path, entries)
    functions = []
    for name, args in entries.items():
        symbol = obj.symbols[name]
        start, end = symbol.offset, symbol.offset + symbol.size
        section = obj.sections[symbol.section].data
        if any(start <= address < end for address in obj.relocations.get(symbol.section, {})):
            raise ValueError(f'unexpected PPC64 relocation in {name}')
        # ELFv2 adds an all-zero traceback marker after the last instruction.
        if section[end - 12 : end] == bytes(12):
            end -= 12
        words = []
        native_frame = 0
        slots = []
        restored = False
        for address in range(start, end, 4):
            data, code = decoded[name][address]
            if len(data) != 4 or data != section[address : address + 4]:
                raise ValueError(f'unexpected PPC64 instruction encoding: {code}')
            word = struct.unpack('<I', data)[0]
            op, _, operands = code.replace('\t', ' ', 1).partition(' ')
            # Register 30 is g. The only numeric 30 allowed here is the
            # immediate mask endpoint used by rlwinm.
            g_operands = operands.rsplit(',', 1)[0] if op == 'rlwinm' else operands
            if re.search(r'\b30\b', g_operands):
                raise ValueError(f"unexpected use of Go's g register: {code}")
            if op == 'stdu' and address == start and (match := re.fullmatch(r'1, -(\d+)\(1\)', operands)):
                native_frame = int(match[1])
                word = 0x60000000
            elif op == 'addi' and operands == f'1, 1, {native_frame}' and native_frame:
                word = 0x60000000
                restored = True
            elif op == 'addi' and (match := re.fullmatch(r'(\d+), 1, (-?\d+)', operands)):
                if match[1] == '1' or restored:
                    raise ValueError(f'unsupported PPC64 stack address: {code}')
                slots.append((len(words), int(match[2]), 1))
            elif match := re.fullmatch(r'(-?\d+), (-?\d+)\(1\)', operands):
                if op not in ('ld', 'lwz', 'std', 'stw') or restored:
                    raise ValueError(f'unsupported PPC64 stack instruction: {code}')
                slots.append((len(words), int(match[2]), 8 if op in ('ld', 'std') else 4))
            elif word == 0x4E800020:
                # Keep every instruction at its original address so local
                # branch displacements and CTR loops stay valid.
                word = 0x48000000 | ((end - address) & 0x03FFFFFC)
                restored = False
            elif word & 0xFC00FFFF == 0x4C000020:
                displacement = end - address
                if displacement > 0x7FFC:
                    raise ValueError(f'conditional return exceeds PPC64 branch range in {name}')
                word = 0x40000000 | (word & 0x03FF0000) | displacement
            elif word >> 26 in (16, 18):
                mask = 0xFFFC if word >> 26 == 16 else 0x03FFFFFC
                sign = (mask + 4) >> 1
                displacement = word & mask
                if word & 3 or not start <= address + (displacement ^ sign) - sign < end:
                    raise ValueError(f'PPC64 branch escapes leaf kernel: {code}')
            elif op in ('bctr', 'bctrl', 'bclrl', 'sc', 'mflr', 'mtlr', '<unknown>'):
                raise ValueError(f'unsupported PPC64 control flow: {code}')
            elif (
                op in ('addi', 'addis', 'add', 'mr', 'sub', 'subf')
                and '1' in operands.split(', ')[: 2 if op.endswith(('i', 'is')) else 3]
            ):
                raise ValueError(f'unexpected PPC64 stack register use: {code}')
            words.append(word)
        bottom = min((offset for _, offset, _ in slots), default=0)
        frame = max(native_frame - bottom, max((offset + width - bottom for _, offset, width in slots), default=0))
        frame = (frame + 7) & ~7
        for index, offset, width in slots:
            relocated = offset - bottom + 32
            if relocated >= 32768 or relocated % width:
                raise ValueError(f'unrepresentable PPC64 stack spill in {name}')
            words[index] = (words[index] & 0xFFFF0000) | relocated
        lines = [f'TEXT ·{name}(SB), NOSPLIT, ${frame}-{8 * (len(args) + 1)}']
        lines.extend(f'\tMOVD {arg}+{8 * i}(FP), R{3 + i}' for i, arg in enumerate(args))
        lines.extend(f'\tWORD $0x{word:08x}' for word in words)
        lines.extend((f'\tMOVD R3, result+{8 * len(args)}(FP)', '\tWORD $0x38000000', '\tRET'))
        functions.append(lines)
    return functions
