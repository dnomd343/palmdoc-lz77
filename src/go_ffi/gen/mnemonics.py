"""Replace machine-code directives only when Go reassembles identical bytes."""

import json
import os
import re
import subprocess
from itertools import groupby

POSITION = re.compile(r'^\s+0x([0-9a-f]+)\s+\d+\s+\(.*:(\d+)\)\s')
HEX_LINE = re.compile(r'^\s+0x[0-9a-f]+ ((?:[0-9a-f]{2}(?: |$)){1,16})')
ASM_ERROR = re.compile(r'^.*\.s:(\d+)(?:[: )])', re.MULTILINE)
DIRECTIVE = re.compile(r'\s*(BYTE|WORD|LONG|DWORD|QUAD) \$0x([0-9a-f]+)')

DIRECTIVE_ALIASES = {'BYTE': 'Y', 'WORD': 'W', 'LONG': 'F', 'DWORD': 'D', 'QUAD': 'Q'}
# Widest first, so adjacent instructions can share a directive.
X86_WIDTHS = {'QUAD': 8, 'LONG': 4, 'WORD': 2, 'BYTE': 1}
DIRECTIVE_WIDTHS = {
    '386': X86_WIDTHS,
    'amd64': X86_WIDTHS,
    'arm': {'WORD': 4},
    'arm64': {'DWORD': 8, 'WORD': 4},
    'loong64': {'WORD': 4},
    'ppc64le': {'DWORD': 8, 'WORD': 4},
    'riscv64': {'WORD': 4},
    's390x': {'DWORD': 8, 'WORD': 4, 'BYTE': 1},
}


def byte_order(arch):
    return 'big' if arch == 's390x' else 'little'


def pack_bytes(data, widths, endian):
    offset = 0
    for directive, size in widths.items():
        while offset + size <= len(data):
            word = int.from_bytes(data[offset : offset + size], endian)
            yield f'{directive} ${word:#x}'
            offset += size
    if offset != len(data):
        raise ValueError(f'{len(data) - offset} machine-code bytes cannot be packed')


def assemble(text, arch, work, go_root):
    source = work / 'mnemonic-probe.s'
    source.write_text(text)
    return subprocess.run(
        [
            str(go_root / 'bin/go'),
            'tool',
            'asm',
            '-I',
            str(go_root / 'pkg/include'),
            '-S',
            '-o',
            str(work / 'mnemonic-probe.o'),
            str(source),
        ],
        check=False,
        env={**os.environ, 'GOROOT': str(go_root), 'GOTOOLCHAIN': 'local', 'GOOS': 'linux', 'GOARCH': arch},
        text=True,
        capture_output=True,
    )


def bytes_listing(listing):
    """Return symbol listings with bytes and relocations, omitting source lines."""
    return [line.strip() for line in listing.splitlines() if HEX_LINE.match(line) or line.startswith('\trel ')]


def candidate(text):
    if not re.fullmatch(r'[A-Z][A-Z0-9.]*\s+[\w%$,.() +*\-×]+', text):
        return False
    op = text.split()[0]
    # Keep position-sensitive instructions in the original layout. Existing
    # symbolic branches remain symbolic in the surrounding generated code.
    if re.search(r'\b(?:PC|SB|FP)\b', text) or op.startswith(('J', 'CALL', 'RET', 'ADR')):
        return False
    if op in ('WORD', 'DWORD', 'LONG', 'QUAD', 'BYTE', 'NOP', 'BR', 'B', 'BL', 'BLR'):
        return False
    # A bare numeric operand can be a PC-relative address in a disassembly.
    return not re.search(r'(?:^|[,\s])-?(?:0x[\da-f]+|\d+)(?:\s*,|\s*$)', text)


def encodings(instructions, arch, work, go_root):
    pending = list(dict.fromkeys(text for text in instructions if candidate(text)))
    while pending:
        source = [
            '#include "textflag.h"',
            'TEXT ·check(SB), NOSPLIT|NOFRAME, $0-0',
            *pending,
            'WORD $0x11223344',  # end position of the final candidate
            'RET',
        ]
        result = assemble('\n'.join(source) + '\n', arch, work, go_root)
        if result.returncode:
            errors = {int(line) - 3 for line in ASM_ERROR.findall(result.stderr)}
            rejected = {i for i in errors if 0 <= i < len(pending)}
            if not rejected:
                unsupported = set(re.findall(r'illegal combination (\w+)', result.stderr))
                rejected = {i for i, text in enumerate(pending) if text.split()[0] in unsupported}
            if not rejected:
                raise RuntimeError(result.stderr)
            pending = [text for i, text in enumerate(pending) if i not in rejected]
            continue
        positions = {}
        machine = bytearray()
        for line in result.stdout.splitlines():
            if match := POSITION.match(line):
                positions.setdefault(int(match[2]), int(match[1], 16))
            elif match := HEX_LINE.match(line):
                machine.extend(bytes.fromhex(match[1]))
        return {
            text: bytes(machine[positions[i] : positions[i + 1]]).hex()
            for i, text in enumerate(pending, 3)
            if i in positions and i + 1 in positions
        }
    return {}


def machine_runs(function, arch):
    """Yield assembly lines and runs of adjacent machine-code directives."""
    widths = DIRECTIVE_WIDTHS[arch]
    endian = byte_order(arch)
    lines = (line for entry in function for line in entry.splitlines())
    for is_machine_code, run in groupby(lines, key=lambda line: DIRECTIVE.fullmatch(line) is not None):
        if not is_machine_code:
            yield from run
            continue
        data = bytearray()
        for line in run:
            directive, encoded = DIRECTIVE.fullmatch(line).groups()
            data.extend(int(encoded, 16).to_bytes(widths[directive], endian))
        yield data


def compact(function, arch):
    """Pack adjacent instructions into the widest Go directives."""
    widths = {DIRECTIVE_ALIASES[name]: size for name, size in DIRECTIVE_WIDTHS[arch].items()}
    for part in machine_runs(function, arch):
        if isinstance(part, str):
            yield part
        else:
            for directive in pack_bytes(part, widths, byte_order(arch)):
                yield '\t' + directive


def translate(functions, arch, work, go_root, min_go_root, disassembler):
    fallback = {'BYTE': 1} if 'BYTE' in DIRECTIVE_WIDTHS[arch] else {'WORD': 4}
    endian = byte_order(arch)
    chunks = [list(machine_runs(function, arch)) for function in functions]
    buffers = [part.hex() for parts in chunks for part in parts if not isinstance(part, str)]
    decoded = json.loads(
        subprocess.check_output(
            [str(disassembler), arch],
            input=json.dumps(buffers),
            text=True,
        )
    )
    instructions = (item['text'] for run in decoded for item in run)
    exact = encodings(instructions, arch, work, go_root)
    compatible = encodings(exact, arch, work, min_go_root)
    exact = {text: code for text, code in exact.items() if compatible.get(text) == code}
    decoded_runs = iter(decoded)
    rendered = []
    count = total = 0
    for parts in chunks:
        lines = []
        for part in parts:
            if isinstance(part, str):
                lines.append(part)
                continue
            run = next(decoded_runs)
            total += len(run)
            for item in run:
                data = bytes.fromhex(item['bytes'])
                if exact.get(item['text']) == item['bytes']:
                    lines.append('\t' + item['text'])
                    count += 1
                else:
                    lines.extend(pack_bytes(data, fallback, endian))
        rendered.append(lines)
    print(f'{arch}: {count}/{total} decoded machine instructions rendered as exact Go mnemonics', flush=True)
    return rendered
