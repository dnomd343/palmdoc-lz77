"""Branch names and instruction reassembly shared by 386 and AMD64."""

from mnemonics import X86_WIDTHS, pack_bytes
from native import assemble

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


def raw(data):
    return [f'\t{line}' for line in pack_bytes(data, X86_WIDTHS, 'little')]


def assemble_rewrites(zig, directory, rewrites, target, machine):
    if not rewrites:
        return []
    lines = ['.intel_syntax noprefix', '.text']
    for code, index in rewrites.items():
        name = f'rewrite{index}'
        lines.extend((f'.type {name}, @function', f'{name}:', code, f'.size {name}, .-{name}'))
    assembled = assemble(zig, directory, target, machine, lines)
    encoded = []
    for index in range(len(rewrites)):
        symbol = assembled.symbols[f'rewrite{index}']
        if symbol.section in assembled.relocated_sections:
            raise ValueError('unexpected relocation in rewritten x86 instructions')
        data = assembled.sections[symbol.section].data
        encoded.append('\n'.join(raw(data[symbol.offset : symbol.offset + symbol.size])))
    return encoded
