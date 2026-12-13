"""Rebase and reassemble S390X leaf kernels for Go ABI0."""

import re
import subprocess

from elf import Object
from native import read_bytes


def raw(data):
    return [f'\tBYTE ${byte:#x}' for byte in data]


def rebase_stack(code, frame):
    def stack_slot(match):
        offset = int(match[1])
        if not 0 <= offset < frame:
            raise ValueError(f'S390X spill outside frame: {code}')
        return f'{offset + 8}({match[2]}%r15)'

    rewritten, count = re.subn(r'(-?\d+)\(([^)]*?)%r15\)', stack_slot, code)
    if count != rewritten.count('%r15'):
        raise ValueError(f'unhandled S390X stack register use: {rewritten}')
    return rewritten


def translate(path, objdump, zig, entries):
    obj = Object(path, 22)
    decoded = read_bytes(objdump, path, entries, '--mcpu=z16')
    functions = []
    assembly = ['.text']
    frames = []
    for index, (name, args) in enumerate(entries.items()):
        symbol = obj.symbols[name]
        start, end = symbol.offset, symbol.offset + symbol.size
        section = obj.sections[symbol.section].data
        native = decoded[name]
        if any(start <= address < end for address in obj.relocations.get(symbol.section, {})):
            raise ValueError(f'unexpected S390X relocation in {name}')
        used = {
            int(reg)
            for _, (_, code) in native.items()
            if not re.match(r'^(stmg|lmg)\s', code)
            for reg in re.findall(r'%r(\d+)\b', code)
        }
        unused = set(range(7, 12)) - used
        if 13 in used and not unused:
            raise ValueError(f'no spare S390X register for g in {name}')
        replacement = min(unused, default=0)
        label_prefix = f'.L{index}_'
        block = f'pdlz77_leaf_{index}'
        assembly.extend((f'.type {block}, @function', f'{block}:'))
        frame = 0
        address = start
        while address < end:
            data, code = native[address]
            if data != section[address : address + len(data)]:
                raise ValueError(f'disassembler bytes differ from ELF: {code}')
            assembly.append(f'{label_prefix}{address - start:x}:')
            address += len(data)
            if re.fullmatch(r'(stmg|lmg)\s+%r\d+, %r15, \d+\(%r15\)', code):
                continue
            if re.fullmatch(r'(lgr\s+%r1, %r15|stg\s+%r1, 0\(%r15\))', code):
                continue
            if match := re.fullmatch(r'aghi\s+%r15, -(\d+)', code):
                if frame:
                    raise ValueError(f'multiple native S390X frames in {name}')
                frame = int(match[1])
                continue
            if code == 'br\t%r14':
                assembly.append(f'jg {label_prefix}{end - start:x}')
                continue
            if re.match(r'(?:br|bas|svc|ex|larl|stmg|lmg|<unknown>)', code) and not re.match(r'brctg?\s', code):
                raise ValueError(f'unsupported S390X control flow: {code}')
            if match := re.search(r'(?:^|[ ,\t])0x([0-9a-f]+)$', code):
                target = int(match[1], 16)
                if not start <= target < end or target not in native:
                    raise ValueError(f'S390X branch escapes leaf kernel: {code}')
                code = code[: match.start(1) - 2] + f'{label_prefix}{target - start:x}'
            if '%r15' in code:
                code = rebase_stack(code, frame)
            code = re.sub(r'%r13\b', f'%r{replacement}', code)
            assembly.append(code)
        assembly.extend((f'{label_prefix}{end - start:x}:', f'.size {block}, .-{block}'))
        lines = [f'TEXT ·{name}(SB), NOSPLIT, ${frame}-{8 * (len(args) + 1)}']
        lines.extend(f'\tMOVD {arg}+{8 * i}(FP), R{2 + i}' for i, arg in enumerate(args))
        functions.append(lines)
        frames.append(frame)

    source = path.parent / 's390-rebased.s'
    output = path.parent / 's390-rebased.o'
    source.write_text('\n'.join(assembly) + '\n')
    subprocess.run([zig, 'cc', '-target', 's390x-linux-gnu', '-c', str(source), '-o', str(output)], check=True)
    translated = Object(output, 22)
    for index, (lines, frame, args) in enumerate(zip(functions, frames, entries.values())):
        symbol = translated.symbols[f'pdlz77_leaf_{index}']
        if translated.relocations.get(symbol.section):
            raise ValueError('unexpected relocation in rebased S390X code')
        data = translated.sections[symbol.section].data[symbol.offset : symbol.offset + symbol.size]
        lines.extend(raw(data))
        lines.append(f'\tMOVD R2, result+{8 * len(args)}(FP)')
        if frame:
            lines.append('\tMOVD 0(R15), R14')
        lines.append('\tRET')
    return functions
