"""Compile the leaf kernels to Linux ELF using Zig or Clang."""

import argparse
import shlex
import subprocess
from pathlib import Path

COMMON_FLAGS = [
    '-std=c++20',
    '-g0',
    '-fno-jump-tables',
    '-fno-exceptions',
    '-fno-rtti',
    '-fno-builtin',
    '-fno-stack-protector',
]
ZIG_TARGETS = {
    'arm64': (
        'aarch64-linux-musl',
        [
            '-fomit-frame-pointer',
            '-mllvm',
            '-reserve-regs-for-regalloc=X18,X28,X29',
        ],
    ),
    'loong64': ('loongarch64-linux-musl', ['-mcpu=baseline-lsx-lasx', '-fno-omit-frame-pointer']),
    'ppc64le': ('powerpc64le-linux-gnu', ['-fomit-frame-pointer', '-mllvm', '-stress-regalloc=8']),
    's390x': ('s390x-linux-gnu', ['-fomit-frame-pointer', '-mllvm', '-stress-regalloc=8']),
}


def compile_with_clang(zig, clang, target, cpu, source, include, output, flags):
    probe = subprocess.run(
        [zig, 'c++', '-target', target, '-mcpu=' + cpu, '-v', '-E', '-x', 'c++', '-'],
        input='',
        capture_output=True,
        text=True,
        check=True,
    )
    includes = probe.stderr.split('#include <...> search starts here:\n')[1].split('End of search list.')[0]
    options = ['-nostdinc']
    for directory in includes.splitlines():
        options.extend(('-isystem', directory.strip()))
    driver = shlex.split(next(line for line in probe.stderr.splitlines() if ' -cc1 ' in line))
    for flag, value in zip(driver, driver[1:]):
        if flag == '-D' and (value.startswith('_LIBCPP') or value.startswith('_LIBCXXABI')):
            options.append('-D' + value)
    subprocess.run(
        [
            clang,
            '--target=' + target,
            '-Os',
            *COMMON_FLAGS,
            '-mllvm',
            '-enable-machine-outliner=never',
            *options,
            *flags,
            '-I',
            str(include),
            '-c',
            str(source),
            '-o',
            str(output),
        ],
        check=True,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--zig', required=True)
    parser.add_argument('--clang', required=True)
    parser.add_argument('arch', choices=('amd64', 'riscv64', *ZIG_TARGETS))
    parser.add_argument('source', type=Path)
    parser.add_argument('include', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    if args.arch in ZIG_TARGETS:
        target, flags = ZIG_TARGETS[args.arch]
        subprocess.run(
            [
                args.zig,
                'c++',
                '-target',
                target,
                '-Oz',
                *COMMON_FLAGS,
                *flags,
                '-I',
                str(args.include),
                '-c',
                str(args.source),
                '-o',
                str(args.output),
            ],
            check=True,
        )
    elif args.arch == 'amd64':
        compile_with_clang(
            args.zig,
            args.clang,
            'x86_64-linux-musl',
            'baseline',
            args.source,
            args.include,
            args.output,
            ['-march=x86-64', '-mno-red-zone', '-fno-omit-frame-pointer', '-ffixed-r11', '-ffixed-r14', '-ffixed-r15'],
        )
    else:
        compile_with_clang(
            args.zig,
            args.clang,
            'riscv64-linux-musl',
            'baseline_rv64',
            args.source,
            args.include,
            args.output,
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
        )


if __name__ == '__main__':
    main()
