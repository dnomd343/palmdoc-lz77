"""Translate LoongArch64 leaf kernels using the Go ABI0 stack layout."""

import re

from elf import Object
from native import check_stack, read_bytes

BRANCHES = {'b', 'beq', 'bne', 'blt', 'bge', 'bltu', 'bgeu', 'beqz', 'bnez'}


def stack_word(word, code, frame):
    operands = re.fullmatch(r'(\w+\.\w+)\s+\$r(\d+), \$r(3|22), (-?\d+)', code)
    if not operands:
        raise ValueError(f'unsupported LoongArch stack or frame-pointer use: {code}')
    op, register, base, immediate = operands.groups()
    offset = int(immediate)
    if base == '3' and op == 'addi.d':
        if register == '3':
            return None, -offset, None
        if register == '22' and offset == frame:
            return None, 0, 0
    if register == '22':
        if base == '3' and op in ('ld.d', 'st.d'):
            return None, 0, offset
        raise ValueError(f"Go's g register would be clobbered: {code}")
    if op == 'addi.d' or op.startswith(('ld.', 'st.')):
        offset += frame if base == '22' else 0
        relocated = (word & ~0x003FFFE0) | ((offset + 8) << 10) | (3 << 5)
        return relocated, 0, offset
    raise ValueError(f'unsupported LoongArch stack access: {code}')


def translate(path, objdump, entries):
    obj = Object(path, 258)
    decoded = read_bytes(objdump, path, entries, '-M', 'numeric')

    functions = []
    for name, args in entries.items():
        symbol = obj.symbols[name]
        start, end = symbol.offset, symbol.offset + symbol.size
        section = obj.sections[symbol.section].data
        if any(start <= address < end for address in obj.relocations.get(symbol.section, {})):
            raise ValueError(f'unexpected relocation in {name}')
        frames = {
            int(match[1])
            for _, code in decoded[name].values()
            if (match := re.fullmatch(r'addi.d\s+\$r3, \$r3, -(\d+)', code))
        }
        if len(frames) > 1:
            raise ValueError(f'unsupported LoongArch stack adjustments in {name}')
        frame = next(iter(frames), 0)
        body = {}
        labels = set()
        deltas = {}
        accesses = {}
        for address in range(start, end, 4):
            data, code = decoded[name][address]
            if data != section[address : address + 4]:
                raise ValueError('disassembler bytes differ from ELF')
            word = int.from_bytes(data, 'little')
            op, _, operands = code.partition('\t')
            line, target, fallthrough = f'WORD $0x{word:08x}', None, True
            if op in BRANCHES:
                pieces = operands.split(', ')
                target = address + int(pieces[-1], 0)
                if not start <= target < end or (target - start) % 4:
                    raise ValueError(f'branch outside {name}: {code}')
                labels.add(target)
                label = f'L{target - start:x}'
                regs = [reg.removeprefix('$').upper() for reg in pieces[:-1]]
                if op == 'b':
                    line, fallthrough = f'JMP {label}', False
                elif op in ('beqz', 'bnez'):
                    line = f'{op[:3].upper()} {regs[0]}, R0, {label}'
                else:
                    line = f'{op.upper()} {", ".join(regs)}, {label}'
            elif word == 0x4C000020:
                line, fallthrough = None, False
            elif op in ('bl', 'jirl', 'syscall', 'break', '<unknown>') or op.startswith('pc'):
                raise ValueError(f'unsupported LoongArch instruction: {code}')
            elif re.search(r'\$r2\b', code):
                raise ValueError(f'unexpected thread pointer use: {code}')
            elif re.search(r'\$r(?:3|22)\b', code):
                rewritten, delta, access = stack_word(word, code, frame)
                if delta:
                    deltas[address] = delta
                if access is not None:
                    accesses[address] = access
                line = '' if rewritten is None else f'WORD $0x{rewritten:08x}'
            body[address] = line, target, fallthrough
        check_stack(body, deltas, accesses, frame)
        lines = [f'TEXT ·{name}(SB), NOSPLIT, ${frame}-{8 * (len(args) + 1)}']
        lines.extend(f'\tMOVV {arg}+{8 * i}(FP), R{4 + i}' for i, arg in enumerate(args))
        for address, (line, _, _) in body.items():
            if address in labels:
                lines.append(f'L{address - start:x}:')
            if line is None:
                lines.extend((f'\tMOVV R4, result+{8 * len(args)}(FP)', '\tRET'))
            elif line:
                lines.append('\t' + line)
        functions.append(lines)
    return functions
