"""Translate RV64G leaf kernels using the Go ABI0 stack layout."""

import re
import struct

from elf import Object
from native import check_stack, read_words

BRANCHES = {'beq', 'bne', 'blt', 'bge', 'bltu', 'bgeu'}


def frame_instruction(word, code):
    if match := re.fullmatch(r'addi\s+x(\d+), x2, ([\-\w]+)', code):
        offset = int(match[2], 0)
        if match[1] == '2':
            return None, -offset, None
        return (word & 0xFFFFF) | ((offset + 8) << 20), 0, offset
    if match := re.fullmatch(r'(\w+)\s+\w+, ([\-\w]+)\(x2\)', code):
        offset = int(match[2], 0)
        slot = offset + 8
        if match[1] in ('sb', 'sh', 'sw', 'sd', 'fsw', 'fsd'):
            return (word & ~0xFE000F80) | ((slot & 31) << 7) | ((slot >> 5) << 25), 0, offset
        if match[1] in ('lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'flw', 'fld'):
            return (word & 0xFFFFF) | (slot << 20), 0, offset
    raise ValueError(f'unsupported RV64 stack instruction: {code}')


def translate(path, objdump, entries, constants):
    obj = Object(path, 243)
    decoded = read_words(objdump, path, entries, '-M', 'no-aliases,numeric')
    functions = []
    for name, args in entries.items():
        symbol = obj.symbols[name]
        start, end = symbol.offset, symbol.offset + symbol.size
        data = obj.sections[symbol.section].data
        relocations = obj.relocations.get(symbol.section, {})
        labels = set()
        body = {}
        deltas = {}
        accesses = {}
        addresses = {}
        for address in range(start, end, 4):
            word, code = decoded[name][address]
            if word != struct.unpack_from('<I', data, address)[0]:
                raise ValueError('disassembler bytes differ from ELF')
            op, _, operands = code.partition('\t')
            if re.search(r'\bx(3|4|8|27|31)\b', code):
                raise ValueError(f'reserved Go register in {code}')
            line, target, fallthrough = f'WORD $0x{word:08x}', None, True
            if address in relocations:
                kind, destination, addend = relocations[address]
                if kind == 23 and op == 'auipc':
                    section = obj.sections[destination.section]
                    if section.name == '.rodata':
                        offset = destination.offset + addend
                        if not 0 <= offset < len(section.data) or obj.relocations.get(destination.section):
                            raise ValueError('unsupported RV64 lookup table')
                        constant = section.data[offset:]
                    else:
                        constant = obj.constant(destination, addend)
                    label = constants.setdefault(constant, f'pdlz77_const_{len(constants)}')
                    register = (word >> 7) & 31
                    addresses[address] = register
                    line = f'MOV ${label}<>(SB), X{register}'
                elif kind == 24 and op in ('addi', 'ld', 'lw', 'lwu', 'fld', 'flw'):
                    if destination.section != symbol.section or destination.offset + addend not in addresses:
                        raise ValueError(f'unpaired RV64 constant relocation: {code}')
                    line = f'WORD $0x{word & 0xFFFFF:08x}'
                else:
                    raise ValueError(f'unsupported RV64 relocation {kind}: {code}')
            elif op in BRANCHES or (op == 'jal' and operands.startswith('x0, ')):
                target = int(operands.rsplit(',', 1)[1].strip(), 0)
                if not start <= target < end or (target - start) % 4:
                    raise ValueError(f'branch outside {name}: {code}')
                labels.add(target)
                label = f'L{target - start:x}'
                if op == 'jal':
                    line, fallthrough = f'JMP {label}', False
                else:
                    regs = operands.rsplit(',', 1)[0].upper()
                    line = f'{op.upper()} {regs}, {label}'
            elif word == 0x00008067:
                line, fallthrough = None, False
            elif op in ('jal', 'jalr', 'auipc', 'ecall', 'ebreak', '<unknown>'):
                raise ValueError(f'unsupported RV64 instruction: {code}')
            elif re.search(r'\bx2\b', code):
                rewritten, delta, access = frame_instruction(word, code)
                if delta:
                    deltas[address] = delta
                if access is not None:
                    accesses[address] = access
                line = '' if rewritten is None else f'WORD $0x{rewritten:08x}'
            body[address] = line, target, fallthrough

        frames = set(map(abs, deltas.values()))
        if len(frames) > 1:
            raise ValueError(f'unsupported stack adjustments in {name}')
        frame = next(iter(frames), 0)
        check_stack(body, deltas, accesses, frame)
        lines = [f'TEXT ·{name}(SB), NOSPLIT, ${frame}-{8 * (len(args) + 1)}']
        lines.extend(f'\tMOV {arg}+{8 * i}(FP), X{10 + i}' for i, arg in enumerate(args))
        for address, (line, _, _) in body.items():
            if address in labels:
                lines.append(f'L{address - start:x}:')
            if line is None:
                lines.extend((f'\tMOV X10, result+{8 * len(args)}(FP)', '\tRET'))
            elif line:
                lines.append('\t' + line)
        functions.append(lines)
    return functions
