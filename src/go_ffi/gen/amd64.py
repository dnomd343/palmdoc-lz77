"""Translate the SysV AMD64 leaf kernels to Go ABI0 assembly."""

import re
import subprocess

from elf import Object
from native import read_bytes, resolve_rewrites

JUMPS = {
    'jmp': 'JMP',
    'je': 'JEQ',
    'jne': 'JNE',
    'jb': 'JCS',
    'jae': 'JCC',
    'jbe': 'JLS',
    'ja': 'JHI',
    'jl': 'JLT',
    'jge': 'JGE',
    'jle': 'JLE',
    'jg': 'JGT',
    'js': 'JMI',
    'jns': 'JPL',
    'jo': 'JOS',
    'jno': 'JOC',
    'jp': 'JPS',
    'jnp': 'JPC',
}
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
    'r12': 'R12',
    'r13': 'R13',
}


def raw(data):
    lines = []
    for size, directive in ((8, 'QUAD'), (4, 'LONG'), (2, 'WORD'), (1, 'BYTE')):
        while len(data) >= size:
            lines.append(f'\t{directive} ${int.from_bytes(data[:size], "little"):#x}')
            data = data[size:]
    return lines


def translate_function(obj, symbol, args, decoded, constants, rewrites):
    start, end = symbol.offset, symbol.offset + symbol.size
    section = obj.sections[symbol.section].data
    relocs = obj.relocations.get(symbol.section, {})
    nodes = {}
    labels = set()
    address = start
    consumed = set()
    while address < end:
        data, code = decoded[address]
        next_address = address + len(data)
        if section[address:next_address] != data:
            raise ValueError('disassembler bytes differ from ELF')
        op, _, operands = code.partition('\t')
        target = None
        if op in JUMPS:
            target = int(operands, 0)
            labels.add(target)
        if op.startswith(('call', 'sys', 'loop')) or op == '<unknown>' or (op.startswith('j') and target is None):
            raise ValueError(f'unsupported AMD64 instruction: {code}')
        relocations = [offset for offset in range(address, next_address) if offset in relocs]
        if relocations:
            (offset,) = relocations
            kind, destination, addend = relocs[offset]
            if kind != 2 or offset != next_address - 4 or not re.search(r'\[rip(?: [+-] 0x[0-9a-f]+)?\]', code):
                raise ValueError(f'unsupported AMD64 relocation: {code}')
            name = constants.setdefault(obj.constant(destination, addend + 4), f'pdlz77_const_{len(constants)}')
            consumed.add(offset)
        else:
            name = None
            if re.search(r'\brip\b', code):
                raise ValueError(f'unrelocated RIP operand: {code}')
        if re.search(r'\br(11|14|15)[dwb]?\b', code):
            raise ValueError(f'reserved register in {code}')
        nodes[address] = data, code, op, operands, target, name
        address = next_address
    if address != end or not labels <= nodes.keys():
        raise ValueError(f'instruction or branch outside {symbol.name}')
    if {offset for offset in relocs if start <= offset < end} != consumed:
        raise ValueError(f'unhandled relocation in {symbol.name}')

    # Track the native stack through the CFG, then map each slot to Go's
    # allocated frame without changing its hardware SP or frame pointer.
    states = {}
    pending = [(start, 0)]
    while pending:
        address, depth = pending.pop()
        if address in states:
            if states[address][0] != depth:
                raise ValueError(f'inconsistent stack depth at {address:#x}')
            continue
        data, code, op, operands, target, _ = nodes[address]
        after = depth
        if op == 'push':
            after += 8
        elif op == 'pop':
            after -= 8
        elif op in ('sub', 'add') and operands.startswith('rsp, '):
            change = int(operands[5:], 0)
            after += change if op == 'sub' else -change
        if after < 0 or (op == 'ret' and after):
            raise ValueError(f'bad native stack adjustment at {address:#x}')
        states[address] = depth, after
        if target is not None:
            pending.append((target, after))
        if op not in ('ret', 'jmp'):
            pending.append((address + len(data), after))

    frame = max(max(state) for state in states.values())
    lines = [f'TEXT ·{symbol.name}(SB), NOSPLIT, ${frame}-{8 * (len(args) + 1)}']
    lines.extend(
        f'\tMOVQ {arg}+{8 * i}(FP), {reg}' for i, (arg, reg) in enumerate(zip(args, ('DI', 'SI', 'DX', 'CX', 'R8')))
    )
    for address, (data, code, op, operands, target, name) in nodes.items():
        if address not in states:
            continue
        if address in labels:
            lines.append(f'L{address - start:x}:')
        depth, after = states[address]
        if target is not None:
            lines.append(f'\t{JUMPS[op]} L{target - start:x}')
        elif op == 'ret':
            lines.extend((f'\tMOVQ AX, result+{8 * len(args)}(FP)', '\tRET'))
        elif op == 'push':
            if operands != 'rbp':
                source = f'${int(operands, 0)}' if re.fullmatch(r'-?0x[0-9a-f]+', operands) else REGISTERS[operands]
                lines.append(f'\tMOVQ {source}, {frame - after}(SP)')
        elif op == 'pop':
            if operands != 'rbp':
                lines.append(f'\tMOVQ {frame - depth}(SP), {REGISTERS[operands]}')
        elif depth != after:
            continue
        elif op == 'mov' and operands == 'rbp, rsp' and depth == 8:
            lines.append(f'\tLEAQ {frame - depth}(SP), R15')
        elif name or re.search(r'\b(rbp|rsp)\b', code):
            if name:
                lines.append(f'\tLEAQ {name}<>(SB), R11')
                code = re.sub(r'\[rip(?: [+-] 0x[0-9a-f]+)?\]', '[r11]', code)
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
        else:
            lines.extend(raw(data))
    return lines


def assemble_rewrites(zig, directory, rewrites):
    if not rewrites:
        return []
    source = directory / 'amd64-rewrites.s'
    obj = directory / 'amd64-rewrites.o'
    lines = ['.intel_syntax noprefix', '.text']
    for code, index in rewrites.items():
        lines.extend(
            (f'.type rewrite{index}, @function', f'rewrite{index}:', code, f'.size rewrite{index}, .-rewrite{index}')
        )
    source.write_text('\n'.join(lines) + '\n')
    subprocess.run([zig, 'cc', '-target', 'x86_64-linux-musl', '-c', str(source), '-o', str(obj)], check=True)
    assembled = Object(obj, 62)
    return [
        '\n'.join(raw(assembled.sections[symbol.section].data[symbol.offset : symbol.offset + symbol.size]))
        for symbol in (assembled.symbols[f'rewrite{i}'] for i in range(len(rewrites)))
    ]


def translate(path, objdump, zig, entries, constants):
    obj = Object(path, 62)
    decoded = read_bytes(objdump, path, entries, '--x86-asm-syntax=intel')
    rewrites = {}
    functions = [
        translate_function(obj, obj.symbols[name], args, decoded[name], constants, rewrites)
        for name, args in entries.items()
    ]
    return resolve_rewrites(functions, assemble_rewrites(zig, path.parent, rewrites))
