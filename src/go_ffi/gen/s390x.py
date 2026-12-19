"""Rebase and reassemble S390X kernels and local calls for Go ABI0."""

import re

from elf import Object, readonly_address
from mnemonics import pack_bytes
from native import LocalCalls, assemble, function_section, read_bytes


def raw(data):
    return [f'\t{line}' for line in pack_bytes(data, {'BYTE': 1}, 'big')]


def rebase_stack(code, frame, bottom):
    def stack_slot(match):
        offset = int(match[1])
        if not bottom <= offset < frame:
            raise ValueError(f'S390X spill outside frame: {code}')
        return f'{offset - bottom + 8}({match[2]}%r15)'

    rewritten, count = re.subn(r'(-?\d+)\(([^)]*?)%r15\)', stack_slot, code)
    if count != rewritten.count('%r15'):
        raise ValueError(f'unhandled S390X stack register use: {rewritten}')
    return rewritten


def emit_symbolic(assembly, block, markers, instruction):
    marker = f'{block}_ref_{len(markers)}'
    markers[marker] = '\t' + instruction
    # Both assemblers encode these relocatable instructions in six bytes.
    # Native branch displacements include the placeholders.
    assembly.extend((f'.type {marker}, @function', f'{marker}:', '.space 6'))


def translate(path, objdump, entries, *, zig, constants):
    obj = Object(path, 22)
    decoded = read_bytes(objdump, path, None, '--mcpu=z16')
    calls = LocalCalls(obj, entries)
    functions = []
    assembly = ['.text']
    frames = []
    references = []
    for index, (symbol, go_name, args) in enumerate(calls.pending):
        name = symbol.name
        start, end = symbol.offset, symbol.offset + symbol.size
        section = function_section(obj, symbol, 2).data
        native = decoded[name]
        relocations = obj.relocations.get(symbol.section, {})
        pending = {offset for offset in relocations if start <= offset < end}
        used = {
            int(reg)
            for _, code in native.values()
            if not re.match(r'^(stmg|lmg)\s', code)
            for reg in re.findall(r'%r(\d+)\b', code)
        }
        unused = set(range(7, 12)) - used
        if 13 in used and not unused:
            raise ValueError(f'no spare S390X register for g in {name}')
        replacement = min(unused, default=0)
        label_prefix = f'.L{index}_'
        block = f'pdlz77_native_{index}'
        assembly.extend((f'.type {block}, @function', f'{block}:'))
        native_frames = [
            int(match[1]) for _, code in native.values() if (match := re.fullmatch(r'aghi\s+%r15, -(\d+)', code))
        ]
        if len(native_frames) > 1:
            raise ValueError(f'multiple native S390X frames in {name}')
        frame = native_frames[0] if native_frames else 0
        # The native ABI reserves 160 bytes for register saves and outgoing
        # linkage. Callee saves below are moved to this function's Go frame.
        bottom = 160 if frame >= 160 else 0
        locals_size = frame - bottom
        saved = None
        save_replacement = args is None and 13 in used
        has_calls = False
        markers = {}

        address = start
        while address < end:
            data, code = native[address]
            if data != section[address : address + len(data)]:
                raise ValueError(f'disassembler bytes differ from ELF: {code}')
            assembly.append(f'{label_prefix}{address - start:x}:')
            offsets = [offset for offset in range(address, address + len(data)) if offset in pending]
            if offsets:
                offset = address + 2
                kind, destination, addend = relocations[offset] if offsets == [offset] else (None, None, None)
                if len(data) == 6 and kind in (19, 20) and code.startswith(('brasl\t%r14, ', 'jg\t')):
                    helper = calls.resolve(symbol, destination.section, destination.offset + addend - 2)
                    emit_symbolic(assembly, block, markers, f'CALL {helper}(SB)')
                    has_calls = True
                    if code.startswith('jg\t'):
                        assembly.append(f'jg {label_prefix}{end - start:x}')
                elif len(data) == 6 and kind == 19 and (match := re.fullmatch(r'larl\s+%r(\d+), .+', code)):
                    if (destination.offset + addend - 2) % 2 or int(match[1]) in (0, 14, 15):
                        raise ValueError(f'unaligned address or reserved S390X register: {code}')
                    reference = readonly_address(obj, destination, addend - 2, constants, min_alignment=2)
                    register = replacement if match[1] == '13' else int(match[1])
                    emit_symbolic(assembly, block, markers, f'LARL ${reference}, R{register}')
                else:
                    raise ValueError(f'unsupported S390X relocation: {code}')
                pending.remove(offset)
                address += len(data)
                continue
            address += len(data)
            if match := re.fullmatch(r'(stmg|lmg)\s+%r(\d+), %r15, (\d+)\(%r15\)', code):
                register = int(match[2])
                store = match[1] == 'stmg'
                if not 6 <= register <= 15 or int(match[3]) != 8 * register + (0 if store else frame):
                    raise ValueError(f'unsupported S390X linkage spill: {code}')
                if store:
                    if saved is not None or address - len(data) != start:
                        raise ValueError(f'unsupported S390X callee save: {code}')
                    saved = register
                elif register != saved:
                    raise ValueError(f'mismatched S390X callee restore: {code}')
                if args is None and register <= 12:
                    mnemonic = 'stmg' if store else 'lmg'
                    assembly.append(f'{mnemonic} %r{register}, %r12, {locals_size + 8}(%r15)')
                continue
            if re.fullmatch(r'(lgr\s+%r1, %r15|stg\s+%r1, 0\(%r15\))', code):
                continue
            if re.fullmatch(r'aghi\s+%r15, -\d+', code):
                continue
            if code == 'br\t%r14':
                assembly.append(f'jg {label_prefix}{end - start:x}')
                continue
            if match := re.fullmatch(r'(brasl\s+%r14, |jg\s+)0x([0-9a-f]+)', code):
                target = int(match[2], 16)
                if match[1].startswith('brasl') or not start <= target < end:
                    helper = calls.resolve(symbol, symbol.section, target)
                    emit_symbolic(assembly, block, markers, f'CALL {helper}(SB)')
                    has_calls = True
                    if match[1].startswith('jg'):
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
                code = rebase_stack(code, frame, bottom)
            code = re.sub(r'%r13\b', f'%r{replacement}', code)
            assembly.append(code)
        assembly.extend((f'{label_prefix}{end - start:x}:', f'.size {block}, .-{block}'))
        if args is None and saved is not None:
            locals_size += 8 * max(0, 13 - saved)
        spill = locals_size + 8
        locals_size += 8 * save_replacement
        args_size = 8 * (len(args) + 1) if args is not None else 0
        lines = [f'TEXT {go_name}(SB), NOSPLIT, ${locals_size}-{args_size}']
        if has_calls:
            lines.append('\tNO_LOCAL_POINTERS')
        if save_replacement:
            lines.append(f'\tMOVD R{replacement}, {spill}(R15)')
        if args is not None:
            lines.extend(f'\tMOVD {arg}+{8 * i}(FP), R{2 + i}' for i, arg in enumerate(args))
        functions.append(lines)
        frames.append((locals_size or has_calls, replacement, spill if save_replacement else None))
        references.append(markers)
        if pending:
            raise ValueError(f'unhandled S390X relocation in {name}')

    calls.validate()
    translated = assemble(zig, path.parent, 's390x-linux-gnu', 22, assembly)
    for index, (lines, frame_data, (_, _, args)) in enumerate(zip(functions, frames, calls.pending, strict=True)):
        frame, replacement, spill = frame_data
        symbol = translated.symbols[f'pdlz77_native_{index}']
        if translated.relocations.get(symbol.section):
            raise ValueError('unexpected relocation in rebased S390X code')
        data = translated.sections[symbol.section].data
        start = symbol.offset
        for marker, instruction in references[index].items():
            offset = translated.symbols[marker].offset
            lines.extend(raw(data[start:offset]))
            lines.append(instruction)
            start = offset + 6
        lines.extend(raw(data[start : symbol.offset + symbol.size]))
        if spill is not None:
            lines.append(f'\tMOVD {spill}(R15), R{replacement}')
        if args is not None:
            lines.append(f'\tMOVD R2, result+{8 * len(args)}(FP)')
        if frame:
            lines.append('\tMOVD 0(R15), R14')
        lines.append('\tRET')
    return functions
