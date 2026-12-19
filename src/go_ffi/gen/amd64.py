"""Translate SysV AMD64 kernels and local calls to Go ABI0 assembly."""

import re

from elf import Object, readonly_address
from native import LocalCalls, function_section, read_bytes, resolve_rewrites, stack_depths
from x86 import JUMPS, assemble_rewrites, raw

REGISTERS = {
    'rax': 'AX',
    'rbx': 'BX',
    'rcx': 'CX',
    'rdx': 'DX',
    'rdi': 'DI',
    'rsi': 'SI',
    'r8': 'R8',
    'r9': 'R9',
    'r10': 'R10',
    'r11': 'R11',
    'r12': 'R12',
    'r13': 'R13',
}
RIP_MEMORY = re.compile(r'\[rip(?: [+-] 0x[0-9a-f]+)?\]$')
EXTENDED_GPR = re.compile(r'\b(r(?:[89]|1[0-5]))[dwb]?\b')
ADDRESS_TEMPS = ('r11', 'r10', 'r12', 'r13', 'r9', 'r8')
FLAG_WRITES = {'add', 'and', 'cmp', 'or', 'sub', 'test', 'xor'}
FLAG_NEUTRAL = {'jmp', 'lea', 'mov', 'movabs', 'nop', 'pop', 'push', 'ret'}
STACK_MEMORY = re.compile(r'(?:(\w+) ptr )?\[(rbp|rsp)( \+ [1248]\*\w+)?(?: ([+-]) (0x[0-9a-f]+|\d+))?\]')
STACK_WIDTHS = {'byte': 1, 'word': 2, 'dword': 4, 'qword': 8, 'xmmword': 16}


def check_alignment_flags(address, nodes, flow):
    # An eight-byte alignment mask leaves the native SP unchanged, but
    # writes flags. Omit it only while those flags remain unobserved.
    pending = list(flow[address][1])
    seen = set()
    while pending:
        pc = pending.pop()
        if pc in seen:
            continue
        seen.add(pc)
        _, code, op, _, _, _ = nodes[pc]
        delta, successors = flow[pc]
        if op in FLAG_WRITES and not delta:
            continue
        if not delta and op not in FLAG_NEUTRAL:
            raise ValueError(f'AMD64 stack alignment flags may be used by {code}')
        pending.extend(successors)


def translate_function(obj, symbol, args, decoded, constants, rewrites, *, go_name=None, link=None):
    start, end = symbol.offset, symbol.offset + symbol.size
    section = obj.sections[symbol.section].data
    relocs = obj.relocations.get(symbol.section, {})
    nodes = {}
    labels = set()
    address = start
    consumed = set()
    calls = {}
    while address < end:
        data, code = decoded[address]
        code = code.split(' #', 1)[0].rstrip()
        next_address = address + len(data)
        if section[address:next_address] != data:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        target = None
        relocations = [offset for offset in range(address, next_address) if offset in relocs]
        if op in JUMPS or op == 'call':
            target = int(operands, 0)
            if op == 'call' or (op == 'jmp' and (relocations or not start <= target < end)):
                if link is None:
                    raise ValueError(f'unsupported AMD64 instruction: {code}')
                if (len(data), data[0]) not in ({(5, 0xE8)} if op == 'call' else {(5, 0xE9), (2, 0xEB)}):
                    raise ValueError(f'unsupported AMD64 direct call encoding: {code}')
                target_section = symbol.section
                if relocations:
                    if relocations != [address + 1]:
                        raise ValueError(f'unsupported AMD64 call relocation: {code}')
                    kind, destination, addend = relocs[address + 1]
                    if kind not in (2, 4) or addend is None:
                        raise ValueError(f'unsupported AMD64 call relocation: {code}')
                    target_section, target = destination.section, destination.offset + addend + 4
                    consumed.add(address + 1)
                calls[address] = link.resolve(symbol, target_section, target)
                relocations = []
                target = None
            else:
                labels.add(target)
        if (
            (op.startswith('call') and address not in calls)
            or op.startswith(('sys', 'loop', 'int', 'iret', '<'))
            or (op.startswith('ret') and code != 'ret')
            or (op.startswith('j') and target is None and address not in calls)
        ):
            raise ValueError(f'unsupported AMD64 instruction: {code}')
        if relocations:
            if len(relocations) != 1:
                raise ValueError(f'multiple AMD64 relocations in: {code}')
            (offset,) = relocations
            kind, destination, addend = relocs[offset]
            if (
                kind != 2
                or addend is None
                or offset != next_address - 4
                or ', ' not in operands
                or op.startswith(('xchg', 'xadd'))
                or not RIP_MEMORY.search(operands)
            ):
                raise ValueError(f'unsupported AMD64 relocation: {code}')
            section_name = obj.sections[destination.section].name if destination.section < len(obj.sections) else ''
            # The established kernel pools contain one naturally aligned
            # constant per reference. LEA must retain the section address.
            width = (
                int(section_name.removeprefix('.rodata.cst'))
                if (op != 'lea' and section_name in ('.rodata.cst4', '.rodata.cst8', '.rodata.cst16'))
                else 0
            )
            name = readonly_address(obj, destination, addend + 4, constants, literal_width=width)
            consumed.add(offset)
        else:
            name = None
            if re.search(r'\brip\b', code):
                raise ValueError(f'unrelocated RIP operand: {code}')
        if {'r14', 'r15'} & set(EXTENDED_GPR.findall(operands)):
            raise ValueError(f'reserved register in {code}')
        if re.search(r'\b(?:ebp|bp|bpl|esp|sp|spl)\b', operands):
            raise ValueError(f'partial AMD64 stack register in {code}')
        nodes[address] = data, code, op, operands, target, name
        address = next_address
    if address != end or not labels <= nodes.keys():
        raise ValueError(f'instruction or branch outside {symbol.name}')
    if {offset for offset in relocs if start <= offset < end} != consumed:
        raise ValueError(f'unhandled relocation in {symbol.name}')

    # Track the native stack through the CFG, then map each slot to Go's
    # allocated frame without changing its hardware SP or frame pointer.
    flow = {}
    for address, (data, _, op, operands, target, _) in nodes.items():
        delta = 0
        if op == 'push':
            delta = 8
        elif op == 'pop':
            delta = -8
        elif op in ('sub', 'add') and operands.startswith('rsp, '):
            change = int(operands[5:], 0)
            delta = change if op == 'sub' else -change
        successors = () if op in ('ret', 'jmp') else (address + len(data),)
        if target is not None:
            successors += (target,)
        flow[address] = delta, successors

    depths = stack_depths(start, flow)
    frame_setups = {pc for pc, (_, _, op, operands, _, _) in nodes.items() if op == 'mov' and operands == 'rbp, rsp'}
    prologue = list(nodes)[:3]
    fixed_frame_pointer = [nodes[pc][1] for pc in prologue[:2]] == ['push\trbp', 'mov\trbp, rsp']
    alignment = None
    if fixed_frame_pointer and len(prologue) == 3 and nodes[prologue[2]][1] == 'and\trsp, -0x8':
        alignment = prologue[2]
        if labels.intersection(prologue):
            raise ValueError(f'branch into AMD64 frame setup in {symbol.name}')
        check_alignment_flags(alignment, nodes, flow)
    frame = max(depths.values())
    used = {register for _, _, _, operands, _, _ in nodes.values() for register in EXTENDED_GPR.findall(operands)}
    temporary = next((register for register in ADDRESS_TEMPS if register not in used), None)
    # Under register pressure, spill only around the individual RIP rewrite.
    spills_address_temp = temporary is None and any(nodes[pc][-1] for pc in depths)
    r15_slot = frame + 8 * spills_address_temp
    save_r15 = args is None and bool(frame_setups)
    locals_size = (r15_slot + 8 * save_r15 + 7) & -8
    args_size = 8 * (len(args) + 1) if args is not None else 0
    lines = [f'TEXT {go_name or '·' + symbol.name}(SB), NOSPLIT, ${locals_size}-{args_size}']
    if calls:
        lines.append('\tNO_LOCAL_POINTERS')
    if save_r15:
        lines.append(f'\tMOVQ R15, {r15_slot}(SP)')
    if args is not None:
        registers = ('DI', 'SI', 'DX', 'CX', 'R8')[: len(args)]
        for i, (arg, register) in enumerate(zip(args, registers, strict=True)):
            lines.append(f'\tMOVQ {arg}+{8 * i}(FP), {register}')
    for address, (data, code, op, operands, target, name) in nodes.items():
        if address not in depths:
            continue
        if address in labels:
            lines.append(f'L{address - start:x}:')
        depth = depths[address]
        delta = flow[address][0]
        if target is not None:
            lines.append(f'\t{JUMPS[op]} L{target - start:x}')
        elif op == 'call':
            if depth % 16 != 8:
                raise ValueError(f'unaligned AMD64 native call stack: {code}')
            link.stack_calls.append((calls[address], depth if depth == frame else 0))
            lines.append(f'\tCALL {calls[address]}(SB)')
        elif op == 'ret' or address in calls:
            if address in calls:
                link.stack_calls.append((calls[address], 0))
                lines.append(f'\tCALL {calls[address]}(SB)')
            if save_r15:
                lines.append(f'\tMOVQ {r15_slot}(SP), R15')
            if args is not None:
                lines.append(f'\tMOVQ AX, result+{8 * len(args)}(FP)')
            lines.append('\tRET')
        elif op == 'push':
            if operands != 'rbp':
                source = f'${int(operands, 0)}' if re.fullmatch(r'-?0x[0-9a-f]+', operands) else REGISTERS[operands]
                lines.append(f'\tMOVQ {source}, {frame - depth - delta}(SP)')
        elif op == 'pop':
            if operands != 'rbp':
                lines.append(f'\tMOVQ {frame - depth}(SP), {REGISTERS[operands]}')
        elif delta or address == alignment:
            continue
        elif op == 'mov' and operands == 'rbp, rsp' and depth == 8:
            lines.append(f'\tLEAQ {frame - depth}(SP), R15')
        elif fixed_frame_pointer and op == 'mov' and operands == 'rsp, rbp' and depth == 8:
            if nodes[address + len(data)][1] != 'pop\trbp':
                raise ValueError(f'unsupported AMD64 frame pointer restore: {code}')
            # Native SP is already at the depth recorded by the frame setup.
            continue
        elif name or re.search(r'\b(rbp|rsp)\b', code):
            if args is None or calls:
                incoming = stack_argument(code, op, depth, bool(frame_setups))
                if incoming is not None:
                    offset, width, operand = incoming
                    if args is not None:
                        raise ValueError(f'AMD64 Go entry reads native stack arguments: {code}')
                    link.require_arguments(go_name, offset + width)
                    # The Go frame contains locals, the saved BP, then the
                    # return address. Native incoming arguments follow those.
                    code = code[: operand.start(2)] + f'rsp + {locals_size + 16 + offset}]' + code[operand.end() :]
                    lines.append(rewrites.setdefault(code, len(rewrites)))
                    continue
            restore = None
            if name:
                scratch = temporary
                if scratch is None:
                    mentioned = EXTENDED_GPR.findall(operands)
                    scratch = next(register for register in ADDRESS_TEMPS if register not in mentioned)
                    lines.append(f'\tMOVQ {REGISTERS[scratch]}, {frame}(SP)')
                    restore = f'\tMOVQ {frame}(SP), {REGISTERS[scratch]}'
                lines.append(f'\tLEAQ {name}, {REGISTERS[scratch]}')
                code = RIP_MEMORY.sub(f'[{scratch}]', code)
            if re.search(r'\brsp\b', code):
                code, replaced = re.subn(r'\[rsp\b', f'[rsp + {frame - depth}', code)
                if not replaced:
                    raise ValueError(f'unsupported SP usage: {code}')
            code = re.sub(r'\brbp\b', 'r15', code)
            # ABI0 does not promise the SysV stack alignment.
            code = re.sub(r'^movdqa\b', 'movdqu', code)
            code = re.sub(r'^movaps\b', 'movups', code)
            code = re.sub(r'^movapd\b', 'movupd', code)
            lines.append(rewrites.setdefault(code, len(rewrites)))
            if restore:
                lines.append(restore)
        else:
            lines.extend(raw(data))
    return lines


def stack_argument(code, op, depth, fixed_frame_pointer):
    if not re.search(r'\b(?:rsp|rbp)\b', code):
        return None
    match = STACK_MEMORY.search(code)
    if match is None:
        if fixed_frame_pointer and depth >= 8 and re.fullmatch(r'add\s+\w+, rbp', code):
            return None
        raise ValueError(f'unsupported AMD64 stack operand: {code}')
    size, base, index, sign, amount = match.groups()
    width = 1 if op == 'lea' else STACK_WIDTHS.get(size)
    offset = int(amount or '0', 0) * (-1 if sign == '-' else 1)
    if base == 'rbp':
        if not fixed_frame_pointer:
            raise ValueError(f'AMD64 frame pointer is not initialized: {code}')
        offset += depth - 8
    if width is not None and 0 <= offset <= depth - width:
        return None
    if width is None or index or offset < depth + 8 or not re.fullmatch(r'mov\s+\w+, .*', code):
        raise ValueError(f'AMD64 stack access outside native frame: {code}')
    return offset - depth - 8, width, match


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 62)
    decoded = read_bytes(objdump, path, None, '--x86-asm-syntax=intel')
    rewrites = {}
    calls = LocalCalls(obj, entries)
    functions = []
    for symbol, name, args in calls.pending:
        function_section(obj, symbol)
        functions.append(
            translate_function(obj, symbol, args, decoded[symbol.name], constants, rewrites, go_name=name, link=calls)
        )
    calls.validate('AMD64')
    return resolve_rewrites(functions, assemble_rewrites(zig, path.parent, rewrites, 'x86_64-linux-musl', 62))
