"""Report executed PalmDOC instruction addresses from a QEMU trace."""

import argparse
import os
import re
import subprocess
from pathlib import Path

SYMBOL_LINE = re.compile(r'^([0-9a-f]+) ([0-9a-f]+) [Tt] (\S*\.pdlz77_\w+_unsafe(?:\.abi0)?)$')
INSTRUCTION_LINE = re.compile(r'^\s*([0-9a-f]+):\s+(.+)$')
TRACE_PC = re.compile(r'^0x([0-9a-fA-F]+):')


def kernel_symbols(binary, nm):
    with binary.open('rb') as executable:
        header = executable.read(18)
    if header[:4] != b'\x7fELF' or header[5:6] not in (b'\x01', b'\x02'):
        raise ValueError('expected a Linux ELF binary')
    endian = 'little' if header[5] == 1 else 'big'
    if int.from_bytes(header[16:18], endian) != 2:
        raise ValueError('expected a non-PIE executable with fixed instruction addresses')

    listing = subprocess.check_output([nm, '-S', '--defined-only', str(binary)], text=True)
    found = {}
    for line in listing.splitlines():
        if match := SYMBOL_LINE.fullmatch(line):
            address, size, name = match.groups()
            found[name] = int(address, 16), int(size, 16)
    if len(found) != 4 or any(size == 0 for _, size in found.values()):
        raise ValueError('expected four sized PalmDOC assembly symbols')
    return found


def disassemble_kernels(binary, objdump, names):
    listing = subprocess.check_output(
        [objdump, '--no-show-raw-insn', '-d', '--disassemble-symbols=' + ','.join(names), str(binary)],
        text=True,
    )
    return {int(match[1], 16): match[2] for line in listing.splitlines() if (match := INSTRUCTION_LINE.match(line))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('trace', type=Path, nargs='?', help='QEMU -one-insn-per-tb -d in_asm log')
    parser.add_argument('--missed', type=Path, help='write instructions absent from the trace')
    parser.add_argument('--nm', default=os.environ.get('LLVM_NM', 'llvm-nm'))
    parser.add_argument('--objdump', default=os.environ.get('LLVM_OBJDUMP', 'llvm-objdump'))
    args = parser.parse_args()
    symbols = kernel_symbols(args.binary, args.nm)
    if args.trace is None:
        print(','.join(f'{start:#x}+{size:#x}' for start, size in symbols.values()))
        return

    with args.trace.open() as log:
        observed = {int(match[1], 16) for line in log if (match := TRACE_PC.match(line))}
    if not observed:
        raise ValueError('the QEMU log contains no instruction addresses')

    disassembly = disassemble_kernels(args.binary, args.objdump, symbols)
    missed = []
    print('kernel,observed,instructions,percent')
    for name, (start, size) in sorted(symbols.items()):
        kernel = name.removesuffix('.abi0').rsplit('.', 1)[-1]
        addresses = {address for address in disassembly if start <= address < start + size}
        if not addresses:
            raise ValueError(f'no disassembly for {kernel}')
        uncovered = addresses - observed
        count = len(addresses) - len(uncovered)
        print(f'{kernel},{count},{len(addresses)},{100 * count / len(addresses):.2f}')
        if args.missed:
            missed.extend(f'{kernel} {address:#x}: {disassembly[address]}' for address in sorted(uncovered))
    if args.missed:
        args.missed.write_text('\n'.join(missed) + '\n')


if __name__ == '__main__':
    main()
