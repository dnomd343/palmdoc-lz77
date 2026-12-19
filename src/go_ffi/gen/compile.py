"""Compile the kernels to Linux ELF using Zig or Clang."""

import argparse
import shlex
import subprocess
from itertools import pairwise
from pathlib import Path

COMMON_FLAGS = [
    '-O3',
    '-std=c++20',
    '-g0',
    '-fno-jump-tables',
    '-fno-exceptions',
    '-fno-rtti',
    '-fno-builtin',
    '-fno-stack-protector',
]
ZIG_TARGETS = {
    '386': ('x86-linux-musl', ['-mcpu=pentium', '-fno-pic', '-fomit-frame-pointer']),
    'loong64': ('loongarch64-linux-musl', ['-mcpu=baseline-lsx-lasx', '-fno-omit-frame-pointer']),
    'ppc64le': ('powerpc64le-linux-gnu', ['-fomit-frame-pointer', '-mllvm', '-stress-regalloc=8']),
    's390x': ('s390x-linux-gnu', ['-fomit-frame-pointer', '-mllvm', '-stress-regalloc=8']),
}

CLANG_TARGETS = {
    'amd64': (
        'x86_64-linux-musl',
        'baseline',
        ['-march=x86-64', '-mno-red-zone', '-fno-omit-frame-pointer', '-ffixed-r11', '-ffixed-r14', '-ffixed-r15'],
    ),
    'arm': (
        'arm-linux-musleabihf',
        'cortex_a7',
        ['-march=armv7-a', '-marm', '-mfpu=none', '-ffixed-r9', '-fomit-frame-pointer'],
    ),
    'arm64': (
        'aarch64-linux-musl',
        'baseline',
        [
            '-march=armv8-a',
            '-mllvm',
            '-inline-threshold=1000',
            '-ffixed-x28',
            '-fomit-frame-pointer',
            '-mllvm',
            '-reserve-regs-for-regalloc=X18,X28,X29',
        ],
    ),
    'riscv64': (
        'riscv64-linux-musl',
        'baseline_rv64',
        [
            '-march=rv64g',
            '-mabi=lp64d',
            '-mno-relax',
            '-fomit-frame-pointer',
            '-ffixed-x4',
            '-ffixed-x8',
            '-ffixed-x27',
            '-ffixed-x31',
        ],
    ),
}


def clang_include_flags(zig, target, cpu):
    probe = subprocess.run(
        [zig, 'c++', '-target', target, '-mcpu=' + cpu, '-v', '-E', '-x', 'c++', '-'],
        input='',
        capture_output=True,
        text=True,
        check=True,
    )
    _, begin, listing = probe.stderr.partition('#include <...> search starts here:\n')
    includes, end, _ = listing.partition('End of search list.')
    invocation = next((line for line in probe.stderr.splitlines() if ' -cc1 ' in line), None)
    if not (begin and end and invocation):
        raise ValueError(f'could not read the Zig C++ include paths and compiler invocation for {target}')

    options = ['-nostdinc']
    for directory in includes.splitlines():
        options.extend(('-isystem', directory.strip()))
    for flag, value in pairwise(shlex.split(invocation)):
        if flag == '-D' and value.startswith(('_LIBCPP', '_LIBCXXABI')):
            options.append('-D' + value)
    return options


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--zig', required=True)
    parser.add_argument('--clang', required=True)
    parser.add_argument('arch', choices=(*CLANG_TARGETS, *ZIG_TARGETS))
    parser.add_argument('source', type=Path)
    parser.add_argument('include', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    if args.arch in ZIG_TARGETS:
        target, flags = ZIG_TARGETS[args.arch]
        compiler = [args.zig, 'c++', '-target', target]
    else:
        target, cpu, flags = CLANG_TARGETS[args.arch]
        compiler = [args.clang, '--target=' + target]
        flags = [
            '-mllvm',
            '-enable-machine-outliner=never',
            *clang_include_flags(args.zig, target, cpu),
            *flags,
        ]
    subprocess.run(
        [*compiler, *COMMON_FLAGS, *flags, '-I', args.include, '-c', args.source, '-o', args.output],
        check=True,
    )


if __name__ == '__main__':
    main()
