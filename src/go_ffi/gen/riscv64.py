"""Translate RV64G kernels and local calls using the Go ABI0 stack layout."""

import re
import struct

from elf import Object, readonly_address
from native import LocalCalls, check_stack, function_section, read_words, require_dead_page

STACK_WIDTHS = {
    'lb': 1,
    'lbu': 1,
    'sb': 1,
    'lh': 2,
    'lhu': 2,
    'sh': 2,
    'lw': 4,
    'lwu': 4,
    'sw': 4,
    'flw': 4,
    'fsw': 4,
    'ld': 8,
    'sd': 8,
    'fld': 8,
    'fsd': 8,
}
BRANCHES = {'beq', 'bne', 'blt', 'bge', 'bltu', 'bgeu'}
ADDRESS_LOW = {'addi', 'lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'flw', 'fld'}
WRITES_FIRST = (ADDRESS_LOW - {'flw', 'fld'}) | {'lui', 'auipc', 'add', 'sub', 'and', 'andi', 'slli'}


def register_access(code, register):
    op, _, operands = code.partition('\t')
    first, _, tail = operands.partition(', ')
    writes = first == f'x{register}' and (op in WRITES_FIRST or op.startswith(('fcvt.l.', 'fcvt.w.', 'fmv.x.')))
    return bool(re.search(rf'\bx{register}\b', tail if writes else operands)), writes


def frame_instruction(word, code):
    if match := re.fullmatch(r'addi\s+x(\d+), x2, ([\-\w]+)', code):
        offset = int(match[2], 0)
        if match[1] == '2':
            return None, -offset, None
        return (word & 0xFFFFF) | ((offset + 8) << 20), 0, (offset, 1)
    if match := re.fullmatch(r'(\w+)\s+\w+, ([\-\w]+)\(x2\)', code):
        offset = int(match[2], 0)
        slot = offset + 8
        if match[1] in ('sb', 'sh', 'sw', 'sd', 'fsw', 'fsd'):
            return (word & ~0xFE000F80) | ((slot & 31) << 7) | ((slot >> 5) << 25), 0, (offset, STACK_WIDTHS[match[1]])
        if match[1] in ('lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'flw', 'fld'):
            return (word & 0xFFFFF) | (slot << 20), 0, (offset, STACK_WIDTHS[match[1]])
    raise ValueError(f'unsupported RV64 stack instruction: {code}')


def translate(path, objdump, entries, *, constants):
    obj = Object(path, 243)
    # Symbol filtering stops at local PC-relative relocation labels in LLVM objdump.
    disassembly = read_words(objdump, path, (), '-M', 'no-aliases,numeric')
    calls = LocalCalls(obj, entries)
    functions = []
    for symbol, go_name, args in calls.pending:
        name = symbol.name
        start, end = symbol.offset, symbol.offset + symbol.size
        data = function_section(obj, symbol, 4).data
        decoded = disassembly[name]
        relocations = obj.relocations.get(symbol.section, {})
        labels = set()
        body = {}
        deltas = {}
        accesses = {}
        addresses = set()
        absolute = {}
        absolute_lows = set()
        residual_pages = {}
        call_halves = {}
        tail_calls = set()
        has_calls = False
        for address in range(start, end, 4):
            word, code = decoded[address]
            if word != struct.unpack_from('<I', data, address)[0]:
                raise ValueError('disassembler bytes differ from ELF')
            op, _, operands = code.partition('\t')
            if re.search(r'\bx(3|4|8|27|31)\b', code):
                raise ValueError(f'reserved Go register in {code}')
            line, target, fallthrough = f'WORD $0x{word:08x}', None, True
            is_jump = op == 'jal' and operands.startswith('x0, ')
            if address in call_halves:
                line, fallthrough = call_halves[address]
                if not fallthrough:
                    tail_calls.add(address)
            elif address in relocations and relocations[address][0] in (18, 19):
                _, destination, addend = relocations[address]
                next_word = decoded.get(address + 4, (0, ''))[0]
                register = (word >> 7) & 31
                link_register = (next_word >> 7) & 31
                if (
                    op != 'auipc'
                    or register not in (1, 6)
                    or next_word & ~0xF8F80 != 0x67
                    or (next_word >> 15) & 31 != register
                    or link_register not in (0, 1)
                    or address + 4 in relocations
                ):
                    raise ValueError(f'unsupported RV64 call pair: {code}')
                destination_name = calls.resolve(symbol, destination.section, destination.offset + addend)
                call_halves[address + 4] = f'CALL {destination_name}(SB)', link_register == 1
                line = ''
                has_calls = True
            elif op in BRANCHES or op == 'jal':
                if address in relocations:
                    kind, destination, addend = relocations[address]
                    if kind != (17 if op == 'jal' else 16):
                        raise ValueError(f'unsupported RV64 branch relocation {kind}: {code}')
                    target = destination.offset + addend
                    target_section = destination.section
                else:
                    target = int(operands.rsplit(',', 1)[1].strip(), 0)
                    target_section = symbol.section
                if op == 'jal' and (not is_jump or target_section != symbol.section or not start <= target < end):
                    if not is_jump and not operands.startswith('x1, '):
                        raise ValueError(f'unsupported RV64 call register: {code}')
                    destination_name = calls.resolve(symbol, target_section, target)
                    line, target, fallthrough = f'CALL {destination_name}(SB)', None, not is_jump
                    has_calls = True
                    if is_jump:
                        tail_calls.add(address)
                elif target_section != symbol.section or not start <= target < end or (target - start) % 4:
                    raise ValueError(f'branch outside {name}: {code}')
                else:
                    labels.add(target)
                    label = f'L{target - start:x}'
                    if is_jump:
                        line, fallthrough = f'JMP {label}', False
                    else:
                        regs = operands.rsplit(',', 1)[0].upper()
                        line = f'{op.upper()} {regs}, {label}'
            elif address in relocations:
                kind, destination, addend = relocations[address]
                if (kind, op) in ((23, 'auipc'), (26, 'lui')):
                    register = (word >> 7) & 31
                    if register in (0, 1, 2):
                        raise ValueError(f'reserved RV64 address register: {code}')
                    if kind == 23:
                        addresses.add(address)
                    else:
                        absolute[register] = address, destination, addend
                    label = readonly_address(obj, destination, addend, constants)
                    line = f'MOV ${label}, X{register}'
                elif kind == 24 and op in ADDRESS_LOW:
                    # The base register can be copied or spilled before the low relocation.
                    if destination.section != symbol.section or destination.offset + addend not in addresses:
                        raise ValueError(f'unpaired RV64 constant relocation: {code}')
                    line = f'WORD $0x{word & 0xFFFFF:08x}'
                elif kind == 27 and op in ADDRESS_LOW:
                    register = (word >> 15) & 31
                    if absolute.pop(register, None) != (address - 4, destination, addend):
                        raise ValueError(f'unpaired RV64 absolute data relocation: {code}')
                    absolute_lows.add(address)
                    if op in ('flw', 'fld') or (word >> 7) & 31 != register:
                        residual_pages[address + 4] = register
                    line = f'WORD $0x{word & 0xFFFFF:08x}'
                else:
                    raise ValueError(f'unsupported RV64 relocation {kind}: {code}')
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
        if absolute or (absolute_lows | call_halves.keys()) & labels:
            raise ValueError(f'incomplete or branched RV64 absolute relocation in {name}')
        for address, register in residual_pages.items():
            volatile = register in {5, 6, 7, *range(11, 18), 28, 29, 30}
            require_dead_page(body, address, end, decoded, register, register_access, volatile)

        frames = set(map(abs, deltas.values()))
        if len(frames) > 1:
            raise ValueError(f'unsupported stack adjustments in {name}')
        frame = next(iter(frames), 0)
        check_stack(body, deltas, accesses, frame)
        args_size = 8 * (len(args) + 1) if args is not None else 0
        lines = [f'TEXT {go_name}(SB), NOSPLIT, ${frame}-{args_size}']
        if has_calls:
            lines.append('\tNO_LOCAL_POINTERS')
        if args is not None:
            lines.extend(f'\tMOV {arg}+{8 * i}(FP), X{10 + i}' for i, arg in enumerate(args))
        for address, (line, _, _) in body.items():
            if address in labels:
                lines.append(f'L{address - start:x}:')
            if line:
                lines.append('\t' + line)
            if line is None or address in tail_calls:
                if args is not None:
                    lines.append(f'\tMOV X10, result+{8 * len(args)}(FP)')
                lines.append('\tRET')
        functions.append(lines)
    calls.validate()
    return functions
