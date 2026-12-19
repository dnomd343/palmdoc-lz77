"""Translate LoongArch64 kernels and local calls to Go ABI0."""

import re

from elf import Object, readonly_address
from native import ARM_WORD, LocalCalls, assemble, check_stack, function_section, read_bytes, require_dead_page

STACK_WIDTHS = {
    'ld.b': 1,
    'ld.bu': 1,
    'st.b': 1,
    'ld.h': 2,
    'ld.hu': 2,
    'st.h': 2,
    'ld.w': 4,
    'ld.wu': 4,
    'st.w': 4,
    'ld.d': 8,
    'st.d': 8,
    'fld.s': 4,
    'fst.s': 4,
    'fld.d': 8,
    'fst.d': 8,
    'addi.d': 1,
}
ZERO_BRANCHES = {
    'beqz': 'BEQ {}, R0',
    'bnez': 'BNE {}, R0',
    'bltz': 'BLT {}, R0',
    'bgez': 'BGE {}, R0',
    'bgtz': 'BLT R0, {}',
    'blez': 'BGE R0, {}',
}
BRANCHES = {'b', 'beq', 'bne', 'blt', 'bge', 'bltu', 'bgeu', *ZERO_BRANCHES}
PAGE_LOADS = {'ld.b', 'ld.bu', 'ld.h', 'ld.hu', 'ld.w', 'ld.wu', 'ld.d', 'fld.s', 'fld.d'}
WRITES_FIRST = PAGE_LOADS | {'addi.d', 'add.d', 'move', 'pcalau12i', 'movfr2gr.s', 'movfr2gr.d'}
NATIVE_G = re.compile(r'\$r22\b')


def register_access(code, register):
    op, _, operands = code.partition('\t')
    first, _, tail = operands.partition(', ')
    writes = op in WRITES_FIRST and first == f'$r{register}'
    return bool(re.search(rf'\$r{register}\b', tail if writes else operands)), writes


def stack_word(word, code, frame):
    operands = re.fullmatch(r'(\w+\.\w+)\s+\$(r\d+|f\d+), \$r(3|22), (-?\d+)', code)
    if not operands:
        raise ValueError(f'unsupported LoongArch stack or frame-pointer use: {code}')
    op, register, base, immediate = operands.groups()
    offset = int(immediate)
    if base == '3' and op == 'addi.d':
        if register == 'r3':
            return None, -offset, None
        if register == 'r22' and offset == frame:
            return None, 0, (0, 1)
    if register == 'r22':
        if base == '3' and op in ('ld.d', 'st.d'):
            return None, 0, (offset, 8)
        raise ValueError(f"Go's g register would be clobbered: {code}")
    if op in STACK_WIDTHS:
        offset += frame if base == '22' else 0
        relocated = (word & ~0x003FFFE0) | ((offset + 8) << 10) | (3 << 5)
        return relocated, 0, (offset, STACK_WIDTHS[op])
    raise ValueError(f'unsupported LoongArch stack access: {code}')


def remap_register(zig, path, native, relocations, name, *, helper=False):
    if any(re.match(r'addi\.d\s+\$r22, \$r3, ', code) for _, code in native.values()):
        return {}, {}
    sites = {address: code for address, (_, code) in native.items() if NATIVE_G.search(code)}
    if not sites:
        return {}, {}
    if sites.keys() & relocations.keys():
        raise ValueError(f'cannot remap LoongArch R22 in a relocation in {name}')
    if any(code.split()[0] in ('bl', 'jirl', 'pcaddu18i') for _, code in native.values()):
        raise ValueError(f'cannot remap LoongArch R22 across a call in {name}')
    used = {int(reg) for _, code in native.values() for reg in re.findall(r'\$r(\d+)\b', code)}
    candidates = range(20, 14, -1) if helper else (*range(29, 22, -1), *range(20, 14, -1))
    replacement = next((reg for reg in candidates if reg not in used), None)
    if replacement is None:
        raise ValueError(f'no spare LoongArch register for R22 in {name}')
    rewritten = {address: NATIVE_G.sub(f'$r{replacement}', code) for address, code in sites.items()}
    plain = {address: code for address, code in rewritten.items() if code.split()[0] not in BRANCHES}
    if not plain:
        return rewritten, {}
    obj = assemble(zig, path.parent, 'loongarch64-linux-musl', 258, ['.text', *plain.values()])
    (section,) = (i for i, item in enumerate(obj.sections) if item.name == '.text')
    data = obj.sections[section].data
    if len(data) != 4 * len(plain) or section in obj.relocated_sections:
        raise ValueError(f'invalid LoongArch register rewrite in {name}')
    return rewritten, dict(zip(plain, (word for (word,) in ARM_WORD.iter_unpack(data)), strict=True))


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 258)
    decoded = read_bytes(objdump, path, None, '-M', 'numeric')
    calls = LocalCalls(obj, entries)

    functions = []
    for symbol, go_name, args in calls.pending:
        name = symbol.name
        start, end = symbol.offset, symbol.offset + symbol.size
        section = function_section(obj, symbol, 4).data
        relocations = obj.relocations.get(symbol.section, {})
        native = decoded[name]
        remapped, words = remap_register(zig, path, native, relocations, name, helper=args is None)
        frames = {
            int(match[1])
            for _, code in native.values()
            if (match := re.fullmatch(r'addi.d\s+\$r3, \$r3, -(\d+)', code))
        }
        if len(frames) > 1:
            raise ValueError(f'unsupported LoongArch stack adjustments in {name}')
        frame = next(iter(frames), 0)
        body = {}
        labels = set()
        deltas = {}
        accesses = {}
        highs = {}
        pairs = []
        residual_pages = {}
        call_halves = {}
        tail_calls = set()
        has_calls = False
        for address in range(start, end, 4):
            data, code = native[address]
            if data != section[address : address + 4]:
                raise ValueError('disassembler bytes differ from ELF')
            word = words.get(address, int.from_bytes(data, 'little'))
            code = remapped.get(address, code)
            op, _, operands = code.partition('\t')
            line, target, fallthrough = f'WORD $0x{word:08x}', None, True
            if address in call_halves:
                line, fallthrough = call_halves[address]
                if not fallthrough:
                    tail_calls.add(address)
            elif (address in relocations and relocations[address][0] in (66, 110)) or op == 'bl':
                if address in relocations:
                    kind, destination, addend = relocations[address]
                    location = destination.section, destination.offset + addend
                else:
                    kind = 66
                    location = symbol.section, address + int(operands, 0)
                destination_name = calls.resolve(symbol, *location)
                call = f'CALL {destination_name}(SB)'
                has_calls = True
                if kind == 110 and op == 'pcaddu18i':
                    register = word & 31
                    next_word = int.from_bytes(section[address + 4 : address + 8], 'little')
                    if (
                        register not in (1, 20)
                        or address + 4 >= end
                        or address + 4 in relocations
                        or next_word & ~0x3FF != 0x4C000000
                        or (next_word >> 5) & 31 != register
                        or next_word & 31 not in (0, 1)
                    ):
                        raise ValueError(f'unsupported LoongArch call pair: {code}')
                    call_halves[address + 4] = call, bool(next_word & 1)
                    line = ''
                elif kind == 66 and op in ('bl', 'b'):
                    line, fallthrough = call, op == 'bl'
                    if not fallthrough:
                        tail_calls.add(address)
                else:
                    raise ValueError(f'unsupported LoongArch call relocation: {code}')
            elif address in relocations:
                kind, destination, addend = relocations[address]
                location = destination.section, destination.offset + addend
                if kind == 71 and op == 'pcalau12i':
                    register = word & 31
                    if register in (0, 1, 2, 3, 21, 22, 30) or register in highs:
                        raise ValueError(f'reserved LoongArch address register: {code}')
                    highs[register] = address, location
                    reference = readonly_address(obj, destination, addend, constants)
                    line = f'MOVV ${reference}, R{register}'
                elif kind == 72 and op in PAGE_LOADS | {'addi.d'}:
                    register = (word >> 5) & 31
                    high = highs.pop(register, None)
                    if high is None or high[1] != location:
                        raise ValueError(f'unpaired LoongArch data relocation: {code}')
                    for between in range(high[0] + 4, address, 4):
                        prior = remapped.get(between, native[between][1])
                        branch, fallthrough = body[between][1:]
                        if branch is not None or not fallthrough or any(register_access(prior, register)):
                            raise ValueError(f'LoongArch page register used before low relocation: {prior}')
                    if op.startswith('fld.') or word & 31 != register:
                        residual_pages[address + 4] = register
                    pairs.append((high[0], address))
                    line = f'WORD $0x{word & ~0x003FFC00:08x}'
                else:
                    raise ValueError(f'unsupported LoongArch relocation {kind}: {code}')
                if re.search(r'\$r(?:2|3|22)\b', code):
                    raise ValueError(f'reserved LoongArch register in {code}')
            elif op in BRANCHES:
                pieces = operands.split(', ')
                target = address + int(pieces[-1], 0)
                if op == 'b' and not start <= target < end:
                    line = f'CALL {calls.resolve(symbol, symbol.section, target)}(SB)'
                    body[address] = line, None, False
                    has_calls = True
                    tail_calls.add(address)
                    continue
                if not start <= target < end or (target - start) % 4:
                    raise ValueError(f'branch outside {name}: {code}')
                labels.add(target)
                label = f'L{target - start:x}'
                regs = [reg.removeprefix('$').upper() for reg in pieces[:-1]]
                if op == 'b':
                    line, fallthrough = f'JMP {label}', False
                elif op in ZERO_BRANCHES:
                    line = f'{ZERO_BRANCHES[op].format(*regs)}, {label}'
                else:
                    line = f'{op.upper()} {', '.join(regs)}, {label}'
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
        if call_halves.keys() & labels:
            raise ValueError(f'branch into a LoongArch call pair in {name}')
        if highs or any(origin < label <= low for origin, low in pairs for label in labels):
            raise ValueError(f'incomplete or branched LoongArch data relocation in {name}')
        for address, register in residual_pages.items():
            require_dead_page(body, address, end, native, register, register_access, 5 <= register <= 20)
        check_stack(body, deltas, accesses, frame)
        args_size = 8 * (len(args) + 1) if args is not None else 0
        lines = [f'TEXT {go_name}(SB), NOSPLIT, ${frame}-{args_size}']
        if has_calls:
            lines.append('\tNO_LOCAL_POINTERS')
        if args is not None:
            lines.extend(f'\tMOVV {arg}+{8 * i}(FP), R{4 + i}' for i, arg in enumerate(args))
        for address, (line, _, _) in body.items():
            if address in labels:
                lines.append(f'L{address - start:x}:')
            if line:
                lines.append('\t' + line)
            if line is None or address in tail_calls:
                if args is not None:
                    lines.append(f'\tMOVV R4, result+{8 * len(args)}(FP)')
                lines.append('\tRET')
        functions.append(lines)
    calls.validate()
    return functions
