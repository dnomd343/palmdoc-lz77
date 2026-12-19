"""Translate ARMv7 A32 kernels and local calls to Go ABI0."""

import re
from itertools import pairwise

from arm64 import CONDITIONS
from elf import Object, readonly_address
from native import ARM_WORD, LocalCalls, assemble_words, function_section, read_words, resolve_rewrites, stack_depths

RETURN_SUFFIXES = {'': '', **CONDITIONS}
BRANCHES = {'b': 'B', **{'b' + src: 'B' + dst for src, dst in CONDITIONS.items()}}
STACK_ADJUST = re.compile(r'(sub|add)\s+sp, sp, #(\w+)')
STACK_MEMORY = re.compile(r'\[sp(?:, #(\w+))?\]$')
STACK_ADDRESS = re.compile(r'add\s+r\d+, sp, #(\w+)$')
PC_LITERAL = re.compile(r'(vldr|ldr)\s+([sdr]\d+), \[pc(?:, #(-?(?:0x[\da-f]+|\d+)))?\](?:\s+@.*)?')


def translate_function(obj, symbol, go_name, args, decoded, rewrites, constants, link):
    start, end = symbol.offset, symbol.offset + symbol.size
    data = obj.sections[symbol.section].data
    relocations = obj.relocations.get(symbol.section, {})
    nodes = {}
    flow = {}
    labels = set()
    saved = 0
    saved_mask = None
    halves = {}
    relative_literals = {}
    addresses = {}
    pairs = []
    literals = {}
    calls = {}
    push_sites = set()
    pop_sites = set()
    mapping = obj.arm_mappings.get(symbol.section, {})
    data_ranges = [(left, right) for left, right in pairwise(sorted({*mapping, len(data)})) if mapping[left] == '$d']
    for address in range(start, end, 4):
        if any(left <= address < right for left, right in data_ranges):
            continue
        word, code = decoded[address]
        if word != ARM_WORD.unpack_from(data, address)[0]:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        delta, target = 0, None
        successors = (address + 4,)
        relocation = relocations.get(address)
        branch_target = int(operands.split()[0], 0) if op in ('b', 'bl') else None
        pc_add = re.fullmatch(r'add\s+(r\d+), (?:pc, \1|\1, pc)', code)
        if pc_add and pc_add[1] in relative_literals and not relocation:
            register = pc_add[1]
            origin, pool_address, destination, addend = relative_literals.pop(register)
            offset = addend + address + 8 - pool_address
            reference = readonly_address(obj, destination, offset, constants, max_alignment=8)
            addresses[address] = f'\tMOVW ${reference}, R{9 if register == 'r10' else register[1:]}'
            pairs.append((origin, address))
        elif relative_literals and (
            op in BRANCHES
            or op.startswith(('bl', 'bx'))
            or any(re.search(rf'\b{register}\b', operands) for register in relative_literals)
        ):
            raise ValueError(f'ARMv7 literal displacement used before PC-relative ADD: {code}')
        elif op == 'bl' or (op == 'b' and (relocation or not start <= branch_target < end)):
            if relocation:
                kind, destination, addend = relocation
                if kind != (28 if op == 'bl' else 29):
                    raise ValueError(f'unsupported ARMv7 call relocation: {code}')
                offset = (((word & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4
                location = destination.section, destination.offset + (offset if addend is None else addend) + 8
            else:
                location = symbol.section, branch_target
            calls[address] = link.resolve(symbol, *location)
            if op == 'b':
                successors = ()
        elif relocation:
            kind, destination, addend = relocations[address]
            register = (word >> 12) & 15
            immediate = ((word >> 4) & 0xF000) | (word & 0xFFF)
            if word >> 28 != 14 or register in (9, 13, 14, 15) or (kind, op) not in ((43, 'movw'), (44, 'movt')):
                raise ValueError(f'unsupported ARMv7 relocation {kind}: {code}')
            if kind == 43 and register not in halves:
                halves[register] = address, destination, immediate, addend
                addresses[address] = ''
            elif kind == 44 and register in halves:
                origin, high_symbol, low_imm, low_addend = halves.pop(register)
                if (destination, addend, immediate) != (high_symbol, low_addend, low_imm):
                    raise ValueError(f'mismatched ARMv7 address halves: {code}')
                register_pattern = rf'\br{register}\b'
                for between in range(origin + 4, address, 4):
                    if re.search(register_pattern, nodes[between][1]) or flow[between][1] != (between + 4,):
                        raise ValueError(f'ARMv7 address register used before MOVT: {code}')
                offset = addend if addend is not None else (low_imm ^ 0x8000) - 0x8000
                reference = readonly_address(obj, destination, offset, constants, max_alignment=8)
                addresses[address] = f'\tMOVW ${reference}, R{9 if register == 10 else register}'
                pairs.append((origin, address))
            else:
                raise ValueError(f'unpaired ARMv7 address relocation: {code}')
        elif match := PC_LITERAL.fullmatch(code):
            register = match[2]
            width = 8 if register.startswith('d') else 4
            offset = address + 8 + int(match[3] or '0', 0)
            if not any(left <= offset <= right - width for left, right in data_ranges):
                raise ValueError(f'ARMv7 literal outside a mapped data range: {code}')
            offsets = [item for item in range(offset, offset + width) if item in relocations]
            if offsets:
                kind, destination, addend = relocations[offset] if offsets == [offset] else (None, None, None)
                if match[1] != 'ldr' or kind not in (2, 3) or addend is not None:
                    raise ValueError(f'unsupported ARMv7 literal relocation: {code}')
                literal_addend = int.from_bytes(data[offset : offset + 4], 'little', signed=True)
                if kind == 3:
                    if word >> 28 != 14:
                        raise ValueError(f'conditional ARMv7 PC-relative literal load: {code}')
                    relative_literals[register] = address, offset, destination, literal_addend
                    addresses[address] = ''
                else:
                    reference = readonly_address(obj, destination, literal_addend, constants, max_alignment=8)
                    addresses[address] = f'\tMOVW ${reference}, R{9 if register == 'r10' else register[1:]}'
            elif match[1] == 'ldr':
                literal = int.from_bytes(data[offset : offset + width], 'little')
                addresses[address] = f'\tMOVW ${literal:#x}, R{9 if register == 'r10' else register[1:]}'
            else:
                payload = data[offset : offset + width]
                label = constants.setdefault(payload, f'pdlz77_const_{len(constants)}')
                literals[address] = label, register
            if register in ('r9', 'r13', 'r14', 'r15'):
                raise ValueError(f'reserved ARMv7 literal register: {code}')
        elif op in BRANCHES:
            target = int(operands.split()[0], 0)
            labels.add(target)
            successors = (target,) if op == 'b' else (*successors, target)
        elif op == 'push' and saved_mask is None and word >> 16 == 0xE92D and word & 0x4000:
            saved_mask = word & 0x3FFF
            saved = (word & 0xFFFF).bit_count() * 4
            delta = saved
            push_sites.add(address)
        elif op == 'pop' and saved_mask is not None and word in (0xE8BD8000 | saved_mask, 0xE8BD4000 | saved_mask):
            delta = -saved
            if word & 0x8000:
                successors = ()
            pop_sites.add(address)
        elif op == 'pop':
            raise ValueError(f'unsupported ARMv7 register restore: {code}')
        elif op.startswith('bx') and op[2:] in RETURN_SUFFIXES and operands == 'lr':
            successors = () if op == 'bx' else successors
        elif match := STACK_ADJUST.fullmatch(code):
            delta = int(match[2], 0) * (1 if match[1] == 'sub' else -1)
        elif re.search(r'\b(?:r9|pc)\b', code) or op.startswith(('bl', 'bx', 'svc', 'udf', 'vpush', 'vpop', '<')):
            raise ValueError(f'unsupported ARMv7 instruction: {code}')
        nodes[address] = word, code, op, target
        flow[address] = delta, successors

    if halves or relative_literals or any(low < label <= high for low, high in pairs for label in labels):
        raise ValueError(f'incomplete or branched ARMv7 address relocation in {symbol.name}')
    depths = stack_depths(start, flow)
    frame = max(depths.values())
    if not labels <= depths.keys():
        raise ValueError(f'unreachable branch label in {symbol.name}')
    # Go owns SP and saves LR in its first word. Native r9 is reserved by
    # Clang, so it can take the place of r10, Go's goroutine register.
    frame_with_args = frame + 4 * max(0, len(args or ()) - 4)
    locals_size = frame_with_args + 4 * bool(literals)
    if args is None:
        # Keep a Go LR slot even for a frameless native helper that reads
        # incoming arguments from its caller's stack.
        locals_size = max(locals_size, 4)
    args_size = 4 * (len(args) + 1) if args is not None else 0
    lines = [f'TEXT {go_name}(SB), NOSPLIT, ${locals_size}-{args_size}']
    if calls:
        lines.append('\tNO_LOCAL_POINTERS')
    for i, arg in enumerate((args or ())[:4]):
        lines.append(f'\tMOVW {arg}+{4 * i}(FP), R{i}')
    if args and len(args) == 5:
        lines.extend((f'\tMOVW {args[4]}+16(FP), R12', f'\tMOVW R12, {frame + 4}(R13)'))
    for address, (word, code, op, target) in nodes.items():
        if address not in depths:
            continue
        if address in labels:
            lines.append(f'L{address - start:x}:')
        if address in calls:
            depth = depths[address]
            if op == 'bl' and depth % 8:
                raise ValueError(f'unaligned ARMv7 native call stack: {code}')
            link.stack_calls.append((calls[address], depth - saved if op == 'bl' and depth == frame else 0))
            lines.append(f'\tBL {calls[address]}(SB)')
            if op == 'b':
                lines.append('\tB finish')
        elif address in push_sites or address in pop_sites:
            restore = address in pop_sites
            if args is None:
                base = frame - depths[address] + 4 - (0 if restore else saved)
                for i, register in enumerate(reg for reg in range(14) if saved_mask & (1 << reg)):
                    reg = f'R{9 if register == 10 else register}'
                    slot = f'{base + 4 * i}(R13)'
                    move = f'{slot}, {reg}' if restore else f'{reg}, {slot}'
                    lines.append(f'\tMOVW {move}')
            if restore and word & 0x8000:
                lines.append('\tB finish')
        elif address in addresses:
            if addresses[address]:
                lines.append(addresses[address])
        elif address in literals:
            label, register = literals[address]
            spill = frame_with_args + 4
            rewrite = rewrites.setdefault(f'vldr {register}, [r12]', len(rewrites))
            lines.extend(
                (f'\tMOVW R12, {spill}(R13)', f'\tMOVW ${label}<>(SB), R12', rewrite, f'\tMOVW {spill}(R13), R12')
            )
        elif target is not None:
            lines.append(f'\t{BRANCHES[op]} L{target - start:x}')
        elif op.startswith('bx'):
            if depths[address] != 0:
                raise ValueError(f'ARMv7 return with active native frame: {code}')
            suffix = RETURN_SUFFIXES[op[2:]]
            lines.append(f'\tB{suffix} finish')
        elif not flow[address][0]:
            if re.search(r'\bsp\b', code):
                memory = STACK_MEMORY.search(code)
                operand = memory or STACK_ADDRESS.fullmatch(code)
                if operand is None and word >> 16 in (0xE88D, 0xE89D, 0xE98D, 0xE99D):
                    # IA starts at SP, IB at SP+4. These transfers do not write back.
                    start_offset = 4 if word & (1 << 24) else 0
                    offset = frame - depths[address] + 4 + start_offset
                    if start_offset + (word & 0xFFFF).bit_count() * 4 > depths[address] - saved:
                        raise ValueError(f'unsupported ARMv7 stack register list: {code}')
                    registers = [reg for reg in range(13) if word & (1 << reg)]
                    if len(registers) != (word & 0xFFFF).bit_count() or 9 in registers:
                        raise ValueError(f'unsupported ARMv7 stack register list: {code}')
                    for i, reg in enumerate(registers):
                        register = f'R{9 if reg == 10 else reg}'
                        slot = f'{offset + 4 * i}(R13)'
                        move = f'{slot}, {register}' if word & (1 << 20) else f'{register}, {slot}'
                        lines.append(f'\tMOVW {move}')
                    continue
                if operand is None:
                    raise ValueError(f'unsupported ARMv7 stack operand: {code}')
                offset = int(operand[1] or '0', 0)
                width = (
                    8
                    if re.match(r'(?:v(?:ldr|str)\s+d\d+|ldrd\b|strd\b)', code)
                    else 1
                    if op.startswith(('ldrb', 'ldrsb', 'strb')) or memory is None
                    else 2
                    if op.startswith(('ldrh', 'ldrsh', 'strh'))
                    else 4
                )
                if offset + width <= depths[address] - saved:
                    offset += frame - depths[address] + 4
                elif op.startswith('ldr') and offset == depths[address] and args and len(args) == 5:
                    offset = frame + 4
                elif args is None and memory and offset >= depths[address] and not op.startswith('v'):
                    incoming = offset - depths[address]
                    link.require_arguments(go_name, incoming + width)
                    offset = locals_size + 8 + incoming
                else:
                    raise ValueError(f'ARMv7 stack access outside locals or arguments: {code}')
                if memory and (pair := re.fullmatch(r'(ldr|str)d\s+r10, r11, ', code[: memory.start()])):
                    # Remapping r10 to r9 breaks the even/consecutive pair
                    # required by LDRD and STRD. Split this stack transfer.
                    for register, displacement in (('r9', offset), ('r11', offset + 4)):
                        single = f'{pair[1]} {register}, [sp, #{displacement}]'
                        lines.append(rewrites.setdefault(single, len(rewrites)))
                else:
                    code = (
                        code[: memory.start()] + f'[sp, #{offset}]' if memory else code.rsplit('#', 1)[0] + str(offset)
                    )
                    lines.append(rewrites.setdefault(re.sub(r'\br10\b', 'r9', code), len(rewrites)))
            elif re.search(r'\br10\b', code):
                lines.append(rewrites.setdefault(re.sub(r'\br10\b', 'r9', code), len(rewrites)))
            else:
                lines.append(f'\tWORD ${word:#x}')
    lines.append('finish:')
    if args is not None:
        lines.append(f'\tMOVW R0, result+{4 * len(args)}(FP)')
    lines.append('\tRET')
    return lines


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 40)
    decoded = read_words(objdump, path, None)
    rewrites = {}
    functions = []
    calls = LocalCalls(obj, entries)
    for symbol, name, args in calls.pending:
        function_section(obj, symbol, 4)
        functions.append(translate_function(obj, symbol, name, args, decoded[symbol.name], rewrites, constants, calls))
    calls.validate('ARMv7')
    encoded = assemble_words(
        zig, path.parent, 'arm-linux-musleabihf', 40, rewrites, '-mcpu=cortex_a7', preamble=('.text', '.arm')
    )
    return resolve_rewrites(functions, encoded)
