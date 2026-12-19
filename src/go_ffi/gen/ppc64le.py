"""Map PPC64LE kernels, local calls, and ELFv2 TOC references to Go assembly."""

import re
import struct

from elf import Object, readonly_address
from native import LocalCalls, function_section, read_bytes, stack_depths

TOC_LOADS = {'lbz', 'lhz', 'lha', 'lwz', 'lwa', 'ld', 'lfs', 'lfd'}
GPR_LOADS = TOC_LOADS - {'lfs', 'lfd'}
THREE_GPRS = {'add', 'sub', 'subf', 'mulld', 'mullw', 'and', 'or', 'xor', 'nor', 'mr', 'ldx', 'lwzx', 'stdx', 'stwx'}
TWO_GPRS = {'addi', 'addis', 'neg', 'sldi', 'srdi', 'slwi', 'srwi', 'rlwinm', 'rlwimi', 'srawi'}
INTEGER_MEMORY = GPR_LOADS | {'stb', 'sth', 'stw', 'std'}
FP_MEMORY = {'lfs', 'lfd', 'stfs', 'stfd'}
FP_INDEXED = {'lfsx', 'lfdx', 'stfsx', 'stfdx'}
STACK_WIDTHS = (
    dict.fromkeys(('lbz', 'stb'), 1)
    | dict.fromkeys(('lhz', 'lha', 'sth'), 2)
    | dict.fromkeys(('lwz', 'lwa', 'stw', 'lfs', 'stfs'), 4)
    | dict.fromkeys(('ld', 'std', 'lfd', 'stfd'), 8)
)
GPR_FIELDS = (
    dict.fromkeys(THREE_GPRS, (21, 16, 11))
    | dict.fromkeys(TWO_GPRS | INTEGER_MEMORY, (21, 16))
    | dict.fromkeys(FP_MEMORY, (16,))
    | dict.fromkeys(FP_INDEXED, (16, 11))
)


def remap_g_register(word, code, replacement):
    op = code.split(None, 1)[0]
    op = op.removesuffix('.')
    if op not in GPR_FIELDS:
        raise ValueError(f'unsupported PPC64 use of Go register R30: {code}')
    # In every supported encoding these fields are all GPR operands. Shift
    # counts, mask bounds, condition fields and FPRs are left untouched.
    for shift in GPR_FIELDS[op]:
        if (word >> shift) & 31 == 30:
            word = (word & ~(31 << shift)) | (replacement << shift)
    return word


def toc_base_dies(decoded, start, end, register):
    for address in range(start, end, 4):
        _, code = decoded[address]
        op, _, operands = code.expandtabs(1).partition(' ')
        fields = operands.strip().split(', ')
        if op.startswith('b'):
            return op == 'blr' and 3 < register <= 12
        if op in {'addi', 'addis', 'li', 'lis', 'mr', 'mffprd'} | GPR_LOADS and fields[0] == str(register):
            return not re.search(rf'\b{register}\b', ', '.join(fields[1:]))
        if re.search(rf'\b{register}\b', operands):
            return False
    return False


def translate(path, objdump, entries, *, constants):
    obj = Object(path, 21)
    decoded = read_bytes(objdump, path, None)
    calls = LocalCalls(obj, entries)
    functions = []
    for symbol, go_name, args in calls.pending:
        name = symbol.name
        start, end = symbol.offset, symbol.offset + symbol.size
        section = function_section(obj, symbol, 4).data
        native = decoded[name]
        relocations = obj.relocations.get(symbol.section, {})
        pending = {offset for offset in relocations if start <= offset < end}
        uses_toc = bool(pending)
        has_calls = False
        mentioned = {int(reg) for _, code in native.values() for reg in re.findall(r'\b\d+\b', code)}
        candidates = range(12, 3, -1) if args is None else range(29, 13, -1)
        replacement = next((reg for reg in candidates if reg not in mentioned), None)
        # ELFv2 adds an all-zero traceback marker after the last instruction.
        if section[end - 12 : end] == bytes(12):
            end -= 12
        words = []
        native_frame = 0
        slots = []
        flow = {}
        highs = {}
        labels = set()
        pairs = []
        replacements = {}
        conditional_returns = set()
        for address in range(start, end, 4):
            data, code = native[address]
            if len(data) != 4 or data != section[address : address + 4]:
                raise ValueError(f'unexpected PPC64 instruction encoding: {code}')
            word = struct.unpack('<I', data)[0]
            op, _, operands = code.replace('\t', ' ', 1).partition(' ')
            successors = (address + 4,)
            delta = 0
            if re.search(r'\b30\b', operands):
                remapped = remap_g_register(word, code, replacement or 29)
                # TOC pairing also reasons about native register numbers.
                if word != remapped and (replacement is None or uses_toc):
                    raise ValueError(f'cannot remap PPC64 register R30 in {name}: {code}')
                word = remapped
            if address in pending:
                pending.remove(address)
                kind, destination, addend = relocations[address]
                if kind == 10 and op in ('b', 'bl') and word & 2 == 0:
                    helper = calls.resolve(symbol, destination.section, destination.offset + addend)
                    replacements[address] = [f'\tCALL {helper}(SB)']
                    has_calls = True
                    if op == 'b':
                        successors = ()
                        replacements[address].append('\tBR finish')
                elif (
                    destination.name == '.TOC.'
                    and (address - start, kind, addend, word) in ((0, 252, 0, 0x3C4C0000), (4, 250, 4, 0x38420000))
                    and {start, start + 4} <= relocations.keys()
                ):
                    word = 0x60000000
                elif kind == 50 and op == 'addis' and (word >> 16) & 31 == 2:
                    register = (word >> 21) & 31
                    if not 3 <= register <= 12 or register in highs:
                        raise ValueError(f'unsupported PPC64 TOC base register: {code}')
                    highs[register] = address, destination, addend
                    word = 0x60000000
                elif kind in (48, 64) and op in TOC_LOADS | {'addi'}:
                    register = (word >> 16) & 31
                    if register not in highs:
                        raise ValueError(f'unpaired PPC64 TOC relocation: {code}')
                    origin, high_symbol, high_addend = highs.pop(register)
                    if (
                        high_symbol != destination
                        or abs(addend - high_addend) >= 32768
                        or (word & (0xFFFC if kind == 64 else 0xFFFF))
                    ):
                        raise ValueError(f'mismatched PPC64 TOC pair: {code}')
                    for between in range(origin + 4, address, 4):
                        text = decoded[name][between][1]
                        if text.startswith('b') or re.search(rf'\b{register}\b', text):
                            raise ValueError(f'PPC64 TOC base used before low relocation: {text}')
                    pairs.append((origin, address))
                    result = (word >> 21) & 31
                    if (op in ('lfs', 'lfd') or result != register) and not toc_base_dies(
                        decoded[name], address + 4, end, register
                    ):
                        raise ValueError(f'PPC64 TOC base reused after relocation: {code}')
                    reference = readonly_address(obj, destination, addend, constants)
                    replacements[address] = [f'\tMOVD ${reference}, R{register}']
                    if op != 'addi' or result != register:
                        replacements[address].append(f'\tWORD $0x{word:08x}')
                else:
                    raise ValueError(f'unsupported PPC64 relocation {kind}: {code}')
            elif op == 'stdu' and (match := re.fullmatch(r'1, -(\d+)\(1\)', operands)):
                if native_frame:
                    raise ValueError(f'multiple PPC64 native frames in {name}')
                native_frame = int(match[1])
                delta = native_frame
                word = 0x60000000
            elif op == 'addi' and operands == f'1, 1, {native_frame}' and native_frame:
                word = 0x60000000
                delta = -native_frame
            elif op == 'addi' and (match := re.fullmatch(r'(\d+), 1, (-?\d+)', operands)):
                if match[1] == '1':
                    raise ValueError(f'unsupported PPC64 stack address: {code}')
                slots.append((len(words), int(match[2]), 0))
            elif match := re.fullmatch(r'(-?\d+), (-?\d+)\(1\)', operands):
                if op not in STACK_WIDTHS:
                    raise ValueError(f'unsupported PPC64 stack instruction: {code}')
                slots.append((len(words), int(match[2]), STACK_WIDTHS[op]))
            elif word == 0x4E800020:
                replacements[address] = ['\tBR finish']
                successors = ()
            elif word & 0xFC00FFFF == 0x4C000020:
                replacements[address] = [f'\tBC {(word >> 21) & 31}, {(word >> 16) & 31}, finish']
                conditional_returns.add(address)
            elif word >> 26 in (16, 18):
                mask = 0xFFFC if word >> 26 == 16 else 0x03FFFFFC
                sign = (mask + 4) >> 1
                displacement = word & mask
                target = address + (displacement ^ sign) - sign
                if word & 2:
                    raise ValueError(f'unsupported PPC64 absolute branch: {code}')
                if word >> 26 == 18 and (word & 1 or not start <= target < end):
                    helper = calls.resolve(symbol, symbol.section, target)
                    replacements[address] = [f'\tCALL {helper}(SB)']
                    has_calls = True
                    if not word & 1:
                        successors = ()
                        replacements[address].append('\tBR finish')
                elif word & 1 or not start <= target < end:
                    raise ValueError(f'unsupported PPC64 branch: {code}')
                else:
                    successors = (target,) if word >> 26 == 18 else (address + 4, target)
                if address not in replacements:
                    labels.add(target)
                    branch = 'BR' if word >> 26 == 18 else f'BC {(word >> 21) & 31}, {(word >> 16) & 31},'
                    replacements[address] = [f'\t{branch} L{target - start:x}']
            elif op in ('mflr', 'mtlr') and operands == '0':
                pass
            elif op in ('bctr', 'bctrl', 'bclrl', 'sc', 'mflr', 'mtlr', '<unknown>'):
                raise ValueError(f'unsupported PPC64 control flow: {code}')
            elif (
                op in ('addi', 'addis', 'add', 'mr', 'sub', 'subf')
                and '1' in operands.split(', ')[: 2 if op.endswith(('i', 'is')) else 3]
            ):
                raise ValueError(f'unexpected PPC64 stack register use: {code}')
            words.append(word)
            flow[address] = delta, successors
        if pending or highs or any(low < label <= high for low, high in pairs for label in labels):
            raise ValueError(f'incomplete or branched PPC64 TOC relocation in {name}')
        depths = stack_depths(start, flow)
        if any(depths.get(address, 0) for address in conditional_returns):
            raise ValueError(f'conditional PPC64 return with active native frame in {name}')
        slots = [
            (index, offset - depths[start + 4 * index], width)
            for index, offset, width in slots
            if start + 4 * index in depths
        ]
        if any(offset < -max(288, native_frame) or offset + width > 32 for _, offset, width in slots):
            raise ValueError(f'PPC64 access outside the native frame or linkage area: {name}')
        bottom = min(0, min((offset for _, offset, _ in slots), default=0)) & -16
        # A stack address can be used for indexed accesses through the end
        # of the native frame, even when no direct spill reaches that offset.
        if any(width == 0 for _, _, width in slots):
            bottom = min(bottom, -(native_frame or 288))
        top = max(0, max((offset + width for _, offset, width in slots), default=0))
        frame = (top - bottom + 7) & ~7
        for index, offset, width in slots:
            relocated = offset - bottom + 32
            if relocated >= 32768 or relocated % (width or 1):
                raise ValueError(f'unrepresentable PPC64 stack spill in {name}')
            words[index] = (words[index] & 0xFFFF0000) | relocated
        args_size = 8 * (len(args) + 1) if args is not None else 0
        lines = [f'TEXT {go_name}(SB), NOSPLIT, ${frame}-{args_size}']
        if has_calls:
            lines.append('\tNO_LOCAL_POINTERS')
        if args is not None:
            lines.extend(f'\tMOVD {arg}+{8 * i}(FP), R{3 + i}' for i, arg in enumerate(args))
        for address, word in zip(range(start, end, 4), words, strict=True):
            if address in labels:
                lines.append(f'L{address - start:x}:')
            lines.extend(replacements.get(address, [f'\tWORD $0x{word:08x}']))
        lines.append('finish:')
        if args is not None:
            lines.append(f'\tMOVD R3, result+{8 * len(args)}(FP)')
        lines.extend(('\tWORD $0x38000000', '\tRET'))
        functions.append(lines)
    calls.validate()
    return functions
