"""Read and reassemble native instructions, and validate stack control flow."""

import re
import subprocess
from graphlib import CycleError, TopologicalSorter
from struct import Struct

from elf import Object

SYMBOL_LINE = re.compile(r'[0-9a-f]+ <(\w[\w.]*)>:')
ARM_WORD = Struct('<I')


class LocalCalls:
    def __init__(self, obj, entries):
        for section in obj.sections:
            if section.size and (section.kind in (14, 15, 16) or section.flags & 0x400 or section.flags & 3 == 3):
                raise ValueError(f'unsupported initialization, TLS, or writable data: {section.name}')
        self.obj = obj
        self.pending = [(obj.symbols[name], f'·{name}', args) for name, args in entries.items()]
        self.locations = {
            (symbol.section, symbol.offset): symbol
            for symbol in obj.symbols.values()
            if symbol.size and 0 < symbol.section < len(obj.sections)
        }
        self.helpers = {}
        self.graph = TopologicalSorter()
        self.stack_arguments = {}
        self.stack_calls = []

    def resolve(self, source, section, offset, *, description=None):
        location = section, offset
        if location not in self.locations:
            destination = description or f'{section}+{offset:#x}'
            raise ValueError(f'{source.name}: call does not target a local function entry: {destination}')
        symbol = self.locations[location]
        self.graph.add((source.section, source.offset), location)
        if location not in self.helpers:
            name = f'pdlz77_helper_{len(self.helpers)}<>'
            self.helpers[location] = name
            self.pending.append((symbol, name, None))
        return self.helpers[location]

    def require_arguments(self, name, size):
        self.stack_arguments[name] = max(self.stack_arguments.get(name, 0), size)

    def validate(self, arch='native'):
        try:
            self.graph.prepare()
        except CycleError as exc:
            chain = ' -> '.join(self.locations[location].name for location in exc.args[1])
            raise ValueError(f'recursive {arch} call chain: {chain}') from exc
        for target, available in self.stack_calls:
            if self.stack_arguments.get(target, 0) > available:
                raise ValueError(f'{arch} call does not provide stack arguments for {target}')


def function_section(obj, symbol, alignment=1):
    if not 0 < symbol.section < len(obj.sections):
        raise ValueError(f'{symbol.name}: undefined native function')
    section = obj.sections[symbol.section]
    if section.kind != 1 or section.flags & 0x407 != 0x6:
        raise ValueError(f'{symbol.name}: expected a read-only executable ELF section')
    if not symbol.size or (symbol.offset | symbol.size) % alignment or symbol.offset + symbol.size > len(section.data):
        raise ValueError(f'{symbol.name}: invalid native function extent')
    for other in obj.symbols.values():
        if other.section != symbol.section or not other.size:
            continue
        if (other.offset, other.size) == (symbol.offset, symbol.size):
            continue
        if max(symbol.offset, other.offset) < min(symbol.offset + symbol.size, other.offset + other.size):
            raise ValueError(f'overlapping native function extent: {other.name}')
    return section


def assemble(zig, directory, target, machine, lines, *flags):
    source = directory / 'rewrites.s'
    output = source.with_suffix('.o')
    source.write_text('\n'.join(lines) + '\n')
    subprocess.run(
        [zig, 'cc', '-target', target, '-g0', *flags, '-c', str(source), '-o', str(output)],
        check=True,
    )
    return Object(output, machine)


def assemble_words(zig, directory, target, machine, rewrites, *flags, preamble=('.text',)):
    if not rewrites:
        return []
    obj = assemble(zig, directory, target, machine, (*preamble, *rewrites), *flags)
    (index,) = (i for i, section in enumerate(obj.sections) if section.name == '.text')
    data = obj.sections[index].data
    if len(data) != ARM_WORD.size * len(rewrites) or index in obj.relocated_sections:
        raise ValueError(f'invalid native rewrite encoding for {target}')
    return [f'\tWORD ${word:#x}' for (word,) in ARM_WORD.iter_unpack(data)]


def read_bytes(objdump, path, entries, *options):
    return read_disassembly(objdump, path, entries, options, r'((?: [0-9a-f]{2})+)', bytes.fromhex)


def read_words(objdump, path, entries, *options):
    return read_disassembly(objdump, path, entries, options, r'\s+([0-9a-f]{8})', lambda word: int(word, 16))


def require_dead_page(body, start, end, decoded, register, access, volatile):
    pending = [start]
    seen = set()
    while pending:
        address = pending.pop()
        if address in seen:
            continue
        seen.add(address)
        if address not in body:
            raise ValueError(f'data page liveness reaches outside function at {address:#x}')
        line, target, fallthrough = body[address]
        reads, writes = access(decoded[address][1], register)
        if reads or (line is None and not volatile):
            raise ValueError(f'data page register reused at {address:#x}')
        if writes:
            continue
        if target is not None:
            pending.append(target)
        if fallthrough and address + 4 < end:
            pending.append(address + 4)


def read_disassembly(objdump, path, entries, options, encoding, decode):
    if entries:
        options = (*options, '--disassemble-symbols=' + ','.join(entries))
    dump = subprocess.check_output([objdump, '-d', *options, str(path)], text=True)
    instruction = re.compile(rf'\s*([0-9a-f]+):{encoding}\s+(.+)')
    functions = {}
    current = None
    for line in dump.splitlines():
        if symbol := SYMBOL_LINE.fullmatch(line):
            current = functions.setdefault(symbol[1], {})
        elif current is not None and (insn := instruction.fullmatch(line)):
            address = int(insn[1], 16)
            current[address] = decode(insn[2]), insn[3].split('<')[0].strip()
    return functions


def check_stack(body, deltas, accesses, frame):
    # Follow all local branches and require a single, consistent native SP
    # at each instruction. This rejects split frames and unexpected writeback.
    flow = {}
    for address, (_, target, fallthrough) in body.items():
        successors = (address + 4,) if fallthrough else ()
        if target is not None:
            successors += (target,)
        flow[address] = deltas.get(address, 0), successors

    for address, depth in stack_depths(next(iter(body)), flow).items():
        after = depth + flow[address][0]
        if after not in (0, frame):
            raise ValueError(f'unexpected native stack depth {after}')
        if address in accesses:
            offset, width = accesses[address]
            if frame not in (depth, after) or not 0 <= offset <= frame - width:
                raise ValueError(f'stack access outside native frame at {address:#x}')


def resolve_rewrites(functions, rewrites):
    """Replace instruction placeholders with reassembled instructions."""
    return [[rewrites[line] if isinstance(line, int) else line for line in function] for function in functions]


def stack_depths(start, instructions):
    """Find the stack depth before each reachable instruction."""
    depths = {}
    pending = [(start, 0)]
    while pending:
        address, depth = pending.pop()
        if address in depths:
            if depths[address] != depth:
                raise ValueError(f'inconsistent native stack at {address:#x}')
            continue
        if address not in instructions:
            raise ValueError(f'control flow outside kernel at {address:#x}')
        depths[address] = depth
        delta, successors = instructions[address]
        after = depth + delta
        if after < 0 or (not successors and after):
            raise ValueError(f'invalid native stack depth at {address:#x}')
        pending.extend((successor, after) for successor in successors)
    return depths
