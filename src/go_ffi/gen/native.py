"""Read LLVM disassembly and validate native stack control flow."""

import re
import subprocess


def read_bytes(objdump, path, entries, *options):
    options = (*options, '--disassemble-symbols=' + ','.join(entries))
    return read_disassembly(objdump, path, options, r'((?: [0-9a-f]{2})+)', bytes.fromhex)


def read_words(objdump, path, entries, *options):
    options = options or ('--disassemble-symbols=' + ','.join(entries),)
    return read_disassembly(objdump, path, options, r'\s+([0-9a-f]{8})', decode_word)


def decode_word(text):
    return int(text, 16)


def read_disassembly(objdump, path, options, encoding, decode):
    dump = subprocess.check_output([objdump, '-d', *options, str(path)], text=True)
    instruction = re.compile(rf'\s*([0-9a-f]+):{encoding}\s+(.+)')
    functions = {}
    current = None
    for line in dump.splitlines():
        if symbol := re.fullmatch(r'[0-9a-f]+ <(\w+)>:', line):
            current = functions.setdefault(symbol[1], {})
        elif current is not None and (insn := instruction.fullmatch(line)):
            address = int(insn[1], 16)
            current[address] = decode(insn[2]), insn[3].split('<')[0].strip()
    return functions


def check_stack(body, deltas, accesses, frame):
    # Follow all local branches and require a single, consistent native SP
    # at each instruction. This rejects split frames and unexpected writeback.
    start = next(iter(body))
    pending = [(start, 0)]
    states = {}
    while pending:
        address, depth = pending.pop()
        if address in states:
            if states[address] != depth:
                raise ValueError(f'inconsistent native stack at {address:#x}')
            continue
        states[address] = depth
        depth += deltas.get(address, 0)
        if depth not in (0, frame):
            raise ValueError(f'unexpected native stack depth {depth}')
        if address in accesses:
            has_frame = frame and frame in (depth, states[address])
            if not has_frame or not 0 <= accesses[address] < frame:
                raise ValueError(f'stack access outside native frame at {address:#x}')
        _, target, fallthrough = body[address]
        if target is not None:
            pending.append((target, depth))
        if fallthrough:
            pending.append((address + 4, depth))
        elif target is None and depth:
            raise ValueError(f'native return with active stack at {address:#x}')


def resolve_rewrites(functions, rewrites):
    """Replace instruction placeholders with reassembled instructions."""
    return [[rewrites[line] if isinstance(line, int) else line for line in function] for function in functions]
