"""Translate the AArch64 leaf kernels to Go ABI0 assembly."""

import re
import struct
import subprocess

from elf import Object
from native import check_stack, read_words, resolve_rewrites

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


def stack_instruction(code):
    # The native frame starts 16 bytes above Go's SP, after its saved LR.
    if match := re.fullmatch(r'(sub|add)\s+sp, sp, #([\-\w]+)', code):
        offset = int(match[2], 0)
        return '', offset if match[1] == 'sub' else -offset, None
    if match := re.fullmatch(r'(mov|add)\s+(x\d+), sp(?:, #([\-\w]+))?', code):
        offset = int(match[3] or '0', 0)
        return f'add {match[2]}, sp, #{offset + 16}', 0, offset
    if match := re.fullmatch(r'(\w+\s+.+), \[sp(?:, #([\-\w]+))?\](!|, #[\-\w]+)?', code):
        immediate = int(match[2] or '0', 0)
        mode = match[3]
        adjustment = -immediate if mode == '!' else -int(mode[3:], 0) if mode else 0
        offset = 0 if mode else immediate
        return f'{match[1]}, [sp, #{offset + 16}]', adjustment, offset
    raise ValueError(f'unsupported stack instruction: {code}')


def translate_function(obj, symbol, args, decoded, constants, stack_ops):
    section = obj.sections[symbol.section]
    relocations = obj.relocations.get(symbol.section, {})
    start, end = symbol.offset, symbol.offset + symbol.size
    body = {}
    deltas = {}
    accesses = {}
    frames = set()
    labels = set()
    pages = {}
    consumed = set()
    for address in range(start, end, 4):
        word, code = decoded[address]
        if word != struct.unpack_from('<I', section.data, address)[0]:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        if ' ' in op:
            op, _, operands = code.partition(' ')
        target, fallthrough = None, True
        line = f'WORD $0x{word:08x}'
        if re.search(r'\b[wx](18|28|29)\b', code):
            raise ValueError(f'reserved Go register in {code}')
        if address in relocations:
            kind, destination, addend = relocations[address]
            data = obj.constant(destination, addend)
            name = constants.setdefault(data, f'pdlz77_const_{len(constants)}')
            if kind == 275 and op == 'adrp':
                register = word & 31
                pages[register] = (name, address)
                line = f'MOVD ${name}<>(SB), R{register}'
            elif kind in (277, 285, 286, 299) and op in ('add', 'ldr'):
                register = (word >> 5) & 31
                if register not in pages or pages[register][0] != name:
                    raise ValueError(f'unpaired constant relocation at {address:#x}')
                consumed.add(pages[register][1])
                line = f'MOVD R{register}, R{word & 31}' if op == 'add' else f'WORD $0x{word & ~(0xFFF << 10):08x}'
            else:
                raise ValueError(f'unsupported ARM64 relocation {kind}: {code}')
        elif op in ('b', 'cbz', 'cbnz', 'tbz', 'tbnz') or op.startswith('b.'):
            branch = int(operands.rsplit(',', 1)[-1].strip(), 0)
            if not start <= branch < end or (branch - start) % 4:
                raise ValueError(f'branch outside {symbol.name}: {code}')
            target = branch
            labels.add(target)
            label = f'L{target - start:x}'
            if op == 'b':
                line, fallthrough = f'B {label}', False
            elif op.startswith('b.'):
                line = f'B{CONDITIONS[op[2:]]} {label}'
            elif op in ('cbz', 'cbnz'):
                register = operands.split(',')[0].strip()
                width = 'W' if register[0] == 'w' else ''
                line = f'{op.upper()}{width} R{register[1:]}, {label}'
            else:
                bit = (word >> 19) & 31 | ((word >> 31) << 5)
                line = f'{op.upper()} ${bit}, R{word & 31}, {label}'
        elif code == 'ret':
            line, fallthrough = None, False
        elif op in ('bl', 'blr', 'br', 'adr', 'adrp', 'svc', 'eret', '<unknown>') or op.startswith('ret'):
            raise ValueError(f'unsupported instruction: {code}')
        elif op.startswith('ldr') and re.fullmatch(r'\w+,\s+0x[0-9a-f]+', operands):
            raise ValueError(f'unsupported PC-relative load: {code}')
        elif re.search(r'\b(?:wsp|sp)\b', code):
            rewritten, delta, access = stack_instruction(code)
            if delta:
                deltas[address] = delta
                frames.add(abs(delta))
            if access is not None:
                accesses[address] = access
            line = stack_ops.setdefault(rewritten, len(stack_ops)) if rewritten else ''
        body[address] = line, target, fallthrough
    if pages and any(address not in consumed for _, address in pages.values()):
        raise ValueError(f'unused constant address in {symbol.name}')
    if len(frames) > 1:
        raise ValueError(f'unsupported stack adjustments in {symbol.name}')
    frame = next(iter(frames), 0)
    check_stack(body, deltas, accesses, frame)
    # Raw instructions contain no calls. NOSPLIT prevents the assembler from
    # introducing a stack check that would require spill metadata for them.
    lines = [f'TEXT ·{symbol.name}(SB), NOSPLIT, ${frame + 16 if frame else 0}-{8 * (len(args) + 1)}']
    lines.extend(f'\tMOVD {name}+{8 * i}(FP), R{i}' for i, name in enumerate(args))
    for address, (line, _, _) in body.items():
        if address in labels:
            lines.append(f'L{address - start:x}:')
        if line is None:
            lines.extend((f'\tMOVD R0, result+{8 * len(args)}(FP)', '\tRET'))
        elif isinstance(line, int):
            lines.append(line)
        elif line:
            lines.append('\t' + line)
    return lines


def assemble_stack(zig, directory, stack_ops):
    if not stack_ops:
        return []
    source = directory / 'stack.s'
    obj = directory / 'stack.o'
    source.write_text('.text\n' + '\n'.join(stack_ops) + '\n')
    subprocess.run([zig, 'cc', '-target', 'aarch64-linux-musl', '-c', str(source), '-o', str(obj)], check=True)
    (text,) = (section.data for section in Object(obj, 183).sections if section.name == '.text')
    return [f'\tWORD $0x{word:08x}' for (word,) in struct.iter_unpack('<I', text)]


def translate(path, objdump, zig, entries, constants):
    obj = Object(path, 183)
    decoded = read_words(objdump, path, entries)
    stack_ops = {}
    functions = [
        translate_function(obj, obj.symbols[name], args, decoded[name], constants, stack_ops)
        for name, args in entries.items()
    ]
    return resolve_rewrites(functions, assemble_stack(zig, path.parent, stack_ops))
