"""Translate AArch64 kernels and their internal calls to Go ABI0 assembly."""

import re

from elf import Object, readonly_address
from native import (
    ARM_WORD,
    LocalCalls,
    assemble_words,
    function_section,
    read_words,
    resolve_rewrites,
    stack_depths,
)

CONDITIONS = {
    'eq': 'EQ',
    'ne': 'NE',
    'hs': 'HS',
    'cs': 'HS',
    'lo': 'LO',
    'cc': 'LO',
    'mi': 'MI',
    'pl': 'PL',
    'vs': 'VS',
    'vc': 'VC',
    'hi': 'HI',
    'ls': 'LS',
    'ge': 'GE',
    'lt': 'LT',
    'gt': 'GT',
    'le': 'LE',
}

# Instruction tables are grouped by how their operands affect page registers.
# fmt: off
LOADS = {
    'ldp', 'ldnp', 'ldr', 'ldrb', 'ldrh', 'ldrsb', 'ldrsh', 'ldrsw',
    'ldur', 'ldurb', 'ldurh', 'ldursb', 'ldursh', 'ldursw',
}
STORES = {'stp', 'stnp', 'str', 'strb', 'strh', 'stur', 'sturb', 'sturh'}
FP_RESULT = {
    'fabs', 'fabd', 'facge', 'facgt', 'fadd', 'fcmeq', 'fcmge', 'fcmgt', 'fcmle', 'fcmlt', 'fcsel',
    'fcvt', 'fcvtas', 'fcvtau', 'fcvtms', 'fcvtmu', 'fcvtns', 'fcvtnu', 'fcvtps', 'fcvtpu', 'fcvtzs', 'fcvtzu',
    'fdiv', 'fmadd', 'fmax', 'fmaxnm', 'fmin', 'fminnm', 'fmsub', 'fmul', 'fmulx', 'fneg', 'fnmadd', 'fnmsub',
    'fnmul', 'frecpe', 'frecps', 'frecpx', 'frinta', 'frinti', 'frintm', 'frintn', 'frintp', 'frintx', 'frintz',
    'frsqrte', 'frsqrts', 'fsqrt', 'fsub', 'scvtf', 'ucvtf',
}
FP_COMPARE = {'fccmp', 'fccmpe', 'fcmp', 'fcmpe'}
VECTOR_FP = {
    'faddp', 'fcvtn', 'fcvtn2', 'fcvtl', 'fcvtl2', 'fmaxp', 'fmaxnmp', 'fminp', 'fminnmp',
    'fmaxv', 'fmaxnmv', 'fminv', 'fminnmv', 'fmla', 'fmls',
}
WRITES_FIRST = LOADS | FP_RESULT | {
    'adc', 'adcs', 'add', 'adds', 'and', 'ands', 'asr', 'bic', 'bics',
    'cinc', 'cinv', 'clz', 'cneg', 'csel', 'cset', 'csetm', 'csinc', 'csinv', 'csneg',
    'eon', 'eor', 'extr', 'fmov', 'lsl', 'lsr', 'madd', 'mneg', 'mov', 'movi', 'movn', 'movz', 'msub', 'mul',
    'mvn', 'mvni',
    'neg', 'negs', 'orn', 'orr', 'rbit', 'rev', 'rev16', 'rev32', 'ror',
    'sbc', 'sbcs', 'sbfiz', 'sbfx', 'sdiv', 'smaddl', 'smsubl', 'smulh', 'smull',
    'smov', 'sub', 'subs', 'sxtb', 'sxth', 'sxtw', 'ubfiz', 'ubfx', 'udiv', 'umaddl', 'umov', 'umulh', 'umull',
    'uxtb', 'uxth',
}
PLAIN = WRITES_FIRST | STORES | FP_COMPARE | VECTOR_FP | {
    'addv', 'bfi', 'bfm', 'bfxil', 'bsl', 'ccmn', 'ccmp', 'cmeq', 'cmge', 'cmgt', 'cmhi', 'cmhs', 'cmle',
    'cmlt', 'cmtst', 'cmn', 'cmp', 'dup', 'ext', 'ins', 'movk', 'nop', 'saddlv', 'smaxv', 'sminv', 'tbl',
    'tbx', 'tst', 'uaddlv', 'umin', 'uminv', 'umax', 'umaxv',
    'xtn', 'xtn2', 'zip1', 'zip2', 'uzp1', 'uzp2', 'trn1', 'trn2',
}
# fmt: on
GPR = re.compile(r'\b[wx](\d+)\b')
EXTENSION_REG = re.compile(r'\b(?:[zp]\d+|za\w*|zt\d+)\b')
ADR_PREL_LO21 = 274
ADR_PREL_PG_HI21 = 275
ADD_ABS_LO12_NC = 277
CONST_LOADS = {
    278: (1, {'ldr': 'b', 'ldrb': 'w', 'ldrsb': 'wx'}),
    284: (2, {'ldr': 'h', 'ldrh': 'w', 'ldrsh': 'wx'}),
    285: (4, {'ldr': 'ws', 'ldrsw': 'x'}),
    286: (8, {'ldr': 'xd'}),
    299: (16, {'ldr': 'q'}),
}


def register_access(op, operands, register):
    """Return whether an instruction reads or fully replaces a general register."""
    destinations = 2 if op in ('ldp', 'ldnp') else int(op in WRITES_FIRST or op in ('adr', 'adrp'))
    fields = operands.split(', ', destinations)
    writes = any(GPR.fullmatch(field) and int(field[1:]) == register for field in fields[:destinations])
    reads = any(int(match) == register for match in GPR.findall(', '.join(fields[destinations:])))
    return reads, writes


def check_constant_pair(origin, consumer, register, instructions, flow, labels):
    # Replacing a page base with the full address is safe only when the consumer
    # is its sole use. Allow unrelated straight-line instructions in the pair.
    for address in range(origin, consumer, 4):
        if address + 4 in labels or flow[address][1] != (address + 4,) or instructions[address][0] == 'bl':
            raise ValueError(f'control flow crosses ARM64 constant pair at {address:#x}')
        if address != origin and any(register_access(*instructions[address], register)):
            raise ValueError(f'ARM64 constant page register changes or escapes at {address:#x}')
    if register_access(*instructions[consumer], register)[1]:
        return
    pending = list(flow[consumer][1])
    seen = set()
    while pending:
        address = pending.pop()
        if address in seen:
            continue
        seen.add(address)
        op, operands = instructions[address]
        reads, writes = register_access(op, operands, register)
        reads |= op in ('bl', 'tail') or (op == 'ret' and not 2 <= register <= 17)
        if reads:
            raise ValueError(f'ARM64 constant page register reused at {address:#x}')
        if not writes:
            pending.extend(flow[address][1])


def stack_instruction(code):
    if match := re.fullmatch(r'(sub|add)\s+sp, sp, #([\-\w]+)', code):
        offset = int(match[2], 0)
        return '', offset if match[1] == 'sub' else -offset, None
    if match := re.fullmatch(r'(mov|add)\s+(x\d+), sp(?:, #([\-\w]+))?', code):
        offset = int(match[3] or '0', 0)
        return f'add {match[2]}, sp, #{{offset}}', 0, (offset, 1, False)
    if match := re.fullmatch(r'(\w+\s+.+), \[sp(?:, #([\-\w]+))?\](!|, #[\-\w]+)?', code):
        immediate = int(match[2] or '0', 0)
        mode = match[3]
        adjustment = -immediate if mode == '!' else -int(mode[3:], 0) if mode else 0
        offset = 0 if mode else immediate
        op, registers = match[1].split(None, 1)
        widths = {'b': 1, 'h': 2, 'w': 4, 's': 4, 'x': 8, 'd': 8, 'q': 16}
        if op in ('ldp', 'stp', 'ldnp', 'stnp', 'ldr', 'str', 'ldur', 'stur'):
            operands = registers.split(', ')
            count = 2 if op.endswith('p') else 1
            if len(operands) != count or any(not re.fullmatch(r'[bhwsxdq](?:\d+|zr)', reg) for reg in operands):
                raise ValueError(f'unsupported ARM64 stack operands: {code}')
            width = sum(widths[reg[0]] for reg in operands)
        elif op in ('ldrb', 'ldrsb', 'strb', 'ldurb', 'ldursb', 'sturb'):
            width = 1
        elif op in ('ldrh', 'ldrsh', 'strh', 'ldurh', 'ldursh', 'sturh'):
            width = 2
        elif op in ('ldrsw', 'ldursw'):
            width = 4
        else:
            raise ValueError(f'unsupported ARM64 stack memory instruction: {code}')
        return f'{match[1]}, [sp, #{{offset}}]', adjustment, (offset, width, mode == '!')
    raise ValueError(f'unsupported stack instruction: {code}')


def translate_function(obj, symbol, name, args, decoded, constants, stack_ops, resolve_call):
    section = function_section(obj, symbol, 4)
    if symbol.section in obj.rel_sections:
        raise ValueError(f'{symbol.name}: ARM64 code requires explicit RELA addends')
    relocations = obj.relocations.get(symbol.section, {})
    start, end = symbol.offset, symbol.offset + symbol.size
    body = {}
    deltas = {}
    accesses = {}
    calls = False
    labels = set()
    instructions = {}
    pages = {}
    pairs = {}
    if any(start <= address < end and address % 4 for address in relocations):
        raise ValueError('unaligned ARM64 relocation')
    for address in range(start, end, 4):
        if address not in decoded:
            raise ValueError(f'no ARM64 instruction decoded at {address:#x}')
        word, code = decoded[address]
        code = code.split('//', 1)[0].rstrip()
        if word != ARM_WORD.unpack_from(section.data, address)[0]:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        if ' ' in op:
            op, _, operands = code.partition(' ')
        target, fallthrough = None, True
        line = f'WORD $0x{word:08x}'
        if {'18', '28', '29'} & set(GPR.findall(operands)) or re.search(r'\bfp\b', operands):
            raise ValueError(f'reserved Go register at {address:#x}: {code}')
        relocation = relocations.get(address)
        if op == 'bl' or (op == 'b' and (relocation or not start <= int(operands, 0) < end)):
            destination = resolve_call(symbol, address, op, operands, relocation)
            line = f'CALL {destination}(SB)'
            calls = True
            fallthrough = op == 'bl'
            if not fallthrough:
                op = 'tail'
        elif relocation:
            kind, destination, addend = relocation
            location = destination.section, destination.offset + addend
            if kind == ADR_PREL_LO21 and op == 'adr' and word & 31 != 31:
                reference = readonly_address(obj, destination, addend, constants)
                line = f'MOVD ${reference}, R{word & 31}'
            elif kind == ADR_PREL_PG_HI21 and op == 'adrp':
                register = word & 31
                if register == 31 or register in pages:
                    raise ValueError(f'invalid or overwritten ARM64 constant page register at {address:#x}')
                pages[register] = (location, address)
                line = ''
            elif kind == ADD_ABS_LO12_NC or kind in CONST_LOADS:
                register = (word >> 5) & 31
                if register not in pages or pages[register][0] != location:
                    raise ValueError(f'unpaired constant relocation at {address:#x}')
                _, origin = pages.pop(register)
                pairs[origin] = address, register
                if kind == ADD_ABS_LO12_NC:
                    if word & 0xFFFFFC00 != 0x91000000 or word & 31 == 31:
                        raise ValueError(f'unsupported ARM64 address add at {address:#x}: {code}')
                    reference = readonly_address(obj, destination, addend, constants)
                    line = f'MOVD ${reference}, R{word & 31}'
                else:
                    width, registers = CONST_LOADS[kind]
                    if operands[0] not in registers.get(op, '') or not operands.endswith(f', [x{register}]'):
                        raise ValueError(f'unsupported ARM64 constant load at {address:#x}: {code}')
                    reference = readonly_address(obj, destination, addend, constants, literal_width=width)
                    body[origin] = f'MOVD ${reference}, R{register}', None, True
            else:
                raise ValueError(f'unsupported ARM64 relocation {kind} at {address:#x}: {code}')
        elif op in ('b', 'cbz', 'cbnz', 'tbz', 'tbnz') or op.startswith('b.'):
            branch = int(operands.rsplit(',', 1)[-1].strip(), 0)
            if not start <= branch < end or (branch - start) % 4:
                raise ValueError(f'branch outside {symbol.name}: {code}')
            label = f'L{branch - start:x}'
            if op in ('cbnz', 'tbnz') and word & 31 == 31:
                line = ''
            elif op == 'b' or (op in ('cbz', 'tbz') and word & 31 == 31):
                line, fallthrough = f'B {label}', False
            elif op.startswith('b.') and op[2:] in CONDITIONS:
                line = f'B{CONDITIONS[op[2:]]} {label}'
            elif op.startswith('b.'):
                raise ValueError(f'unsupported ARM64 branch condition: {code}')
            elif op in ('cbz', 'cbnz'):
                width = '' if word >> 31 else 'W'
                line = f'{op.upper()}{width} R{word & 31}, {label}'
            else:
                bit = (word >> 19) & 31 | ((word >> 31) << 5)
                line = f'{op.upper()} ${bit}, R{word & 31}, {label}'
            if line:
                target = branch
                labels.add(target)
        elif code == 'ret':
            line, fallthrough = None, False
        elif op not in PLAIN or EXTENSION_REG.search(operands):
            raise ValueError(f'instruction outside the supported ARM64 subset at {address:#x}: {code}')
        elif word & 0x3B000000 == 0x18000000:
            raise ValueError(f'unsupported PC-relative load at {address:#x}: {code}')
        elif re.search(r'\b(?:wsp|sp)\b', code):
            line, delta, access = stack_instruction(code)
            if delta % 16:
                raise ValueError(f'unaligned ARM64 stack adjustment: {code}')
            deltas[address] = delta
            if access is not None:
                accesses[address] = access
        instructions[address] = op, operands
        body[address] = line, target, fallthrough
    if pages:
        raise ValueError(f'unused ARM64 constant page relocation at {next(iter(pages.values()))[1]:#x}')
    flow = {
        address: (
            deltas.get(address, 0),
            ((address + 4,) if fallthrough else ()) + ((target,) if target is not None else ()),
        )
        for address, (_, target, fallthrough) in body.items()
    }
    depths = stack_depths(start, flow)
    for origin, (consumer, register) in pairs.items():
        if consumer in depths:
            check_constant_pair(origin, consumer, register, instructions, flow, labels)
    frame = max(depths.values())
    # Keep Go's SP fixed while rebasing each access from its native depth.
    locals_size = frame + 16 if frame else 0
    # Larger Go prologues use R20, which internal AAPCS64 calls must preserve.
    if args is None and locals_size + 16 > 0xF0:
        raise ValueError(f'ARM64 helper frame too large: {symbol.name}')
    args_size = 8 * (len(args) + 1) if args is not None else 0
    lines = [f'TEXT {name}(SB), NOSPLIT, ${locals_size}-{args_size}']
    if calls:
        lines.append('\tNO_LOCAL_POINTERS')
    if args is not None:
        lines.extend(f'\tMOVD {arg}+{8 * i}(FP), R{i}' for i, arg in enumerate(args))
    for address, (line, _, fallthrough) in body.items():
        if address not in depths:
            continue
        if address in labels:
            lines.append(f'L{address - start:x}:')
        if address in accesses:
            offset, width, pre_indexed = accesses[address]
            depth = depths[address] + (deltas[address] if pre_indexed else 0)
            if not 0 <= offset <= depth - width:
                raise ValueError(f'stack access outside native frame at {address:#x}')
            rewritten = line.format(offset=16 + frame - depth + offset)
            lines.append(stack_ops.setdefault(rewritten, len(stack_ops)))
        elif line:
            lines.append('\t' + line)
        if not fallthrough and (line is None or line.startswith('CALL ')):
            # A native tail branch still needs the Go entry's ABI0 return slot.
            if args is not None:
                lines.append(f'\tMOVD R0, result+{8 * len(args)}(FP)')
            lines.append('\tRET')
    return lines


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 183, encoding=(2, 1))
    decoded = read_words(objdump, path, None)
    stack_ops = {}
    functions = []
    calls = LocalCalls(obj, entries)

    def resolve_call(source, address, op, operands, relocation):
        if relocation:
            kind, destination, addend = relocation
            if kind != (283 if op == 'bl' else 282):
                raise ValueError(f'unsupported ARM64 call relocation {kind} at {address:#x}: {op} {operands}')
            location = destination.section, destination.offset + addend
            description = destination.name or str(location)
        else:
            target = int(operands, 0)
            location = source.section, target
            description = f'{source.name}+{target - source.offset:#x}'
        return calls.resolve(source, *location, description=description)

    for symbol, name, args in calls.pending:
        try:
            function = translate_function(
                obj, symbol, name, args, decoded.get(symbol.name, {}), constants, stack_ops, resolve_call
            )
        except ValueError as exc:
            section = obj.sections[symbol.section].name if 0 < symbol.section < len(obj.sections) else 'undefined'
            raise ValueError(f'{symbol.name} ({section}+{symbol.offset:#x}): {exc}') from exc
        functions.append(function)
    calls.validate('ARM64')
    encoded = assemble_words(zig, path.parent, 'aarch64-linux-musl', 183, stack_ops)
    return resolve_rewrites(functions, encoded)
