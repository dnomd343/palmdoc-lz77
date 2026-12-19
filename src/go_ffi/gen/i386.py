"""Translate i386 cdecl kernels and local calls to Go ABI0."""

import re
from functools import cache

from elf import Object, readonly_address
from native import LocalCalls, function_section, read_bytes, resolve_rewrites, stack_depths
from x86 import JUMPS, assemble_rewrites, raw

REGISTERS = {f'e{reg.lower()}': reg for reg in ('AX', 'BX', 'CX', 'DX', 'BP', 'SI', 'DI')}
STACK_MEMORY = re.compile(r'\[esp(?P<index> \+ [1248]\*e\w+)?(?: \+ (?P<offset>0x[0-9a-f]+))?\]')
ABSOLUTE_MEMORY = re.compile(r'\[(?:([1248]\*e\w+)(?: [+-] (?:0x[0-9a-f]+|\d+))?|(?:0x[0-9a-f]+|\d+))\]$')
STACK_WIDTHS = {'byte': 1, 'word': 2, 'dword': 4, 'qword': 8, 'tbyte': 10, 'xmmword': 16}
OUTGOING_SIZE = 32


def translate_function(obj, symbol, args, decoded, rewrites, constants=None, *, go_name=None, link=None, cleanups=None):
    start, end = symbol.offset, symbol.offset + symbol.size
    data = obj.sections[symbol.section].data
    nodes = {}
    flow = {}
    labels = set()
    references = {}
    relocations = obj.relocations.get(symbol.section, {})
    consumed = set()
    calls = {}
    call_sites = {}
    memory_pushes = set()
    address = start
    while address < end:
        instruction, code = decoded[address]
        next_address = address + len(instruction)
        if data[address:next_address] != instruction:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        delta, target = 0, None
        successors = (next_address,)
        offsets = [offset for offset in range(address, next_address) if offset in relocations]
        if op == 'call' or (op == 'jmp' and (offsets or not start <= int(operands, 0) < end)):
            if link is None or (len(instruction), instruction[0]) not in (
                {(5, 0xE8)} if op == 'call' else {(5, 0xE9), (2, 0xEB)}
            ):
                raise ValueError(f'unsupported i386 instruction: {code}')
            target_section, destination_offset = symbol.section, int(operands, 0)
            if offsets:
                if offsets != [address + 1]:
                    raise ValueError(f'unsupported i386 call relocation: {code}')
                kind, destination, addend = relocations[address + 1]
                if kind not in (2, 4) or addend is not None:
                    raise ValueError(f'unsupported i386 call relocation: {code}')
                target_section = destination.section
                destination_offset = destination.offset + int.from_bytes(instruction[1:], 'little', signed=True) + 4
                consumed.add(address + 1)
                offsets = []
            calls[address] = link.resolve(symbol, target_section, destination_offset)
            cleanup = cleanups.get((target_section, destination_offset), 0)
            if op == 'call':
                delta = -cleanup
            elif cleanup:
                raise ValueError(f'i386 tail call changes stack cleanup: {code}')
            if op == 'jmp':
                successors = ()
        elif op in JUMPS:
            target = int(operands, 0)
            labels.add(target)
            successors = (target,) if op == 'jmp' else (*successors, target)
        elif op in ('push', 'pop'):
            if op == 'push' and operands.startswith('dword ptr ') and STACK_MEMORY.fullmatch(operands[10:]):
                memory_pushes.add(address)
            elif operands not in REGISTERS and not (op == 'push' and re.fullmatch(r'-?(?:0x[0-9a-f]+|\d+)', operands)):
                raise ValueError(f'unsupported i386 stack operand: {code}')
            delta = 4 if op == 'push' else -4
        elif op in ('sub', 'add') and operands.startswith('esp, '):
            delta = int(operands[5:], 0) * (1 if op == 'sub' else -1)
        elif code == 'ret' or (
            args is None and code == 'ret\t0x4' and cleanups.get((symbol.section, symbol.offset)) == 4
        ):
            successors = ()
        elif op.startswith(('j', 'call', 'ret', 'sys', 'loop', 'int', 'iret', '<')) or re.search(r'\b[fg]s:', code):
            raise ValueError(f'unsupported i386 instruction: {code}')
        if offsets:
            offset = next_address - 4
            if offsets != [offset]:
                raise ValueError(f'unsupported i386 relocation field: {code}')
            kind, destination, addend = relocations[offset]
            if kind != 1 or addend is not None or delta or target is not None:
                raise ValueError(f'unsupported i386 relocation {kind}: {code}')
            addend = int.from_bytes(instruction[-4:], 'little', signed=True)
            references[address] = readonly_address(obj, destination, addend, constants)
            consumed.add(offset)
        nodes[address] = instruction, code, op, operands, target
        flow[address] = delta, successors
        address = next_address
    if address != end or consumed != {offset for offset in relocations if start <= offset < end}:
        raise ValueError(f'instruction or relocation outside {symbol.name}')
    # Removed ADD/SUB instructions set flags, so accept them only in the
    # prologue or epilogue where the native function does not use those flags.
    # Materialize flags for adjustments in functions with native calls.
    # Their argument pushes and cleanup can appear in the middle of loops.
    prologue = True
    if not calls:
        for address, (_, code, op, _, _) in nodes.items():
            if flow[address][0] and op == 'sub' and (not prologue or address in labels):
                raise ValueError(f'unexpected i386 frame allocation: {code}')
            if flow[address][0] and op == 'add':
                following = flow[address][1][0]
                while nodes[following][2] == 'pop':
                    following = flow[following][1][0]
                if nodes[following][2] != 'ret':
                    raise ValueError(f'unexpected i386 frame teardown: {code}')
            prologue = prologue and op == 'push'
    depths = stack_depths(start, flow)
    frame = max(depths.values())
    if not labels <= depths.keys():
        raise ValueError(f'unreachable branch label in {symbol.name}')
    # Keep cdecl's incoming stack arguments in private slots. The native
    # compiler can reuse them without overwriting Go's pointer arguments.
    outgoing = OUTGOING_SIZE if calls else 0
    args_size = 4 * (len(args) + 1) if args is not None else 0
    scratch = frame + outgoing + args_size
    locals_size = scratch + 4 * bool(references or calls or memory_pushes)
    lines = [f'TEXT {go_name or '·' + symbol.name}(SB), NOSPLIT, ${locals_size}-{args_size}']
    if calls:
        lines.append('\tNO_LOCAL_POINTERS')
    for i, arg in enumerate(args or ()):
        lines.extend((f'\tMOVL {arg}+{4 * i}(FP), AX', f'\tMOVL AX, {outgoing + frame + 4 * (i + 1)}(SP)'))
    for address, (instruction, code, op, operands, target) in nodes.items():
        if address not in depths:
            continue
        if address in labels:
            lines.append(f'L{address - start:x}:')
        depth = depths[address]
        slot = outgoing + frame - depth
        if address in references:
            reference = references[address]
            if op == 'mov' and operands.split(', ')[0] in REGISTERS and '[' not in operands:
                lines.append(f'\tMOVL ${reference}, {REGISTERS[operands.split(', ')[0]]}')
            elif (
                (memory := ABSOLUTE_MEMORY.search(code))
                and (
                    op
                    in (
                        'mov',
                        'movsx',
                        'movzx',
                        'lea',
                        'add',
                        'sub',
                        'and',
                        'or',
                        'xor',
                        'test',
                        'movss',
                        'movsd',
                        'addss',
                        'addsd',
                        'mulss',
                        'mulsd',
                        'subss',
                        'subsd',
                        'divss',
                        'divsd',
                        'fld',
                        'fild',
                        'fadd',
                        'fsub',
                        'fsubr',
                        'fmul',
                        'fdiv',
                        'fdivr',
                    )
                    or op == 'cmp'
                )
                and (',' in operands or op.startswith('f'))
            ):
                # Use an otherwise unused register so the memory form can be
                # reassembled verbatim. MOV preserves flags around the access.
                register = next(
                    reg
                    for reg in ('eax', 'ecx', 'edx')
                    if not re.search(rf'\b(?:{reg}|{reg[1:]}|{reg[1]}[lh])\b', operands)
                )
                go_reg = REGISTERS[register]
                index = f' + {memory[1]}' if memory[1] else ''
                rewritten = code[: memory.start()] + f'[{register}{index}]'
                lines.extend(
                    (
                        f'\tMOVL {go_reg}, {scratch}(SP)',
                        f'\tLEAL {reference}, {go_reg}',
                        rewrites.setdefault(rewritten, len(rewrites)),
                        f'\tMOVL {scratch}(SP), {go_reg}',
                    )
                )
            else:
                raise ValueError(f'unsupported i386 read-only operand: {code}')
        elif target is not None:
            lines.append(f'\t{JUMPS[op]} L{target - start:x}')
        elif op == 'ret' or address in calls:
            if address in calls:
                tail = op == 'jmp'
                source = (
                    outgoing + frame - depth
                    if not tail
                    else (locals_size + 4 if args is None else outgoing + frame + 4)
                )
                available = depth if not tail else (None if args is None else args_size - 4)
                marker = f'\tCALL {calls[address]}(SB)'
                call_sites[len(lines)] = calls[address], source, available, tail
                lines.append(marker)
                if not tail:
                    continue
            if args is not None:
                lines.append(f'\tMOVL AX, result+{4 * len(args)}(FP)')
            lines.append('\tRET')
        elif op == 'push' and address not in memory_pushes:
            value = REGISTERS.get(operands, f'${operands}')
            lines.append(f'\tMOVL {value}, {slot - 4}(SP)')
        elif op == 'pop':
            lines.append(f'\tMOVL {slot}(SP), {REGISTERS[operands]}')
        elif flow[address][0] and calls and address not in memory_pushes:
            # Do the arithmetic on a temporary holding the reconstructed
            # native SP. Keep the resulting flags and the Go SP unchanged.
            lines.extend(
                (
                    f'\tMOVL AX, {scratch}(SP)',
                    f'\tLEAL {slot}(SP), AX',
                    f'\t{op.upper()}L ${abs(flow[address][0])}, AX',
                    f'\tMOVL {scratch}(SP), AX',
                )
            )
        elif not flow[address][0] or address in memory_pushes:
            if re.search(r'\besp\b', code):
                match = STACK_MEMORY.search(code)
                if not match:
                    raise ValueError(f'unsupported i386 stack operand: {code}')
                offset = int(match['offset'] or '0', 0)
                if offset >= depth + 4 and args is None:
                    if match['index']:
                        raise ValueError(f'indexed i386 incoming stack argument: {code}')
                    incoming_offset = offset - depth - 4
                    size_match = re.search(r'(\w+) ptr ', code)
                    width = 1 if op == 'lea' else STACK_WIDTHS.get(size_match[1] if size_match else '')
                    if width is None:
                        raise ValueError(f'unknown i386 argument width: {code}')
                    link.require_arguments(go_name, incoming_offset + width)
                    slot = locals_size - depth
                elif not (offset < depth or depth + 4 <= offset < depth + args_size):
                    raise ValueError(f'i386 stack access outside locals or arguments: {code}')
                memory = f'[esp{match['index'] or ''} + {slot + offset}]'
                if address in memory_pushes:
                    # Read the source at the old native SP before updating its
                    # private stack slot. Preserve the register and flags.
                    load = f'mov eax, dword ptr {memory}'
                    lines.extend(
                        (
                            f'\tMOVL AX, {scratch}(SP)',
                            rewrites.setdefault(load, len(rewrites)),
                            f'\tMOVL AX, {outgoing + frame - depth - 4}(SP)',
                            f'\tMOVL {scratch}(SP), AX',
                        )
                    )
                else:
                    code = code[: match.start()] + memory + code[match.end() :]
                    lines.append(rewrites.setdefault(code, len(rewrites)))
            else:
                lines.extend(raw(instruction))
    return lines, call_sites, scratch


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 3)
    decoded = read_bytes(objdump, path, None, '--x86-asm-syntax=intel')
    rewrites = {}
    functions = []
    calls = LocalCalls(obj, entries)
    lowered = {}
    cleanups = {}
    for location, symbol in calls.locations.items():
        modes = {code for _, code in decoded.get(symbol.name, {}).values() if code.split()[0] == 'ret'}
        if modes == {'ret\t0x4'}:
            # SysV i386 returns certain structures through a hidden pointer
            # and removes that one argument itself.
            cleanups[location] = 4
    for symbol, name, args in calls.pending:
        function_section(obj, symbol)
        lowered[name] = translate_function(
            obj, symbol, args, decoded[symbol.name], rewrites, constants, go_name=name, link=calls, cleanups=cleanups
        )
    calls.validate('i386')

    @cache
    def argument_size(name):
        size = calls.stack_arguments.get(name, 0)
        if name.startswith('·'):
            return size
        # A tail branch can forward its caller's arguments even when the
        # intermediate function doesn't read those slots itself.
        tails = [argument_size(target) for target, _, _, tail in lowered[name][1].values() if tail]
        return max(size, max(tails, default=0))

    for name, (lines, sites, scratch) in lowered.items():
        for index, (target, source, available, _) in reversed(sites.items()):
            width = (argument_size(target) + 3) & -4
            if width > OUTGOING_SIZE or width > (argument_size(name) if available is None else available):
                raise ValueError(f'i386 call does not provide stack arguments for {target}')
            if width:
                moves = [f'\tMOVL AX, {scratch}(SP)']
                for offset in range(0, width, 4):
                    moves.extend((f'\tMOVL {source + offset}(SP), AX', f'\tMOVL AX, {offset}(SP)'))
                lines[index:index] = [*moves, f'\tMOVL {scratch}(SP), AX']
        functions.append(lines)
    return resolve_rewrites(functions, assemble_rewrites(zig, path.parent, rewrites, 'x86-linux-musl', 3))
