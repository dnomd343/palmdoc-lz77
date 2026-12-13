"""Read the sections, symbols, and RELA entries of an ELF64 object."""

import struct
from dataclasses import dataclass


@dataclass(frozen=True)
class Section:
    name: str
    kind: int
    flags: int
    data: bytes
    link: int
    info: int


@dataclass(frozen=True)
class Symbol:
    name: str
    kind: int
    section: int
    offset: int
    size: int


def name_at(table, offset):
    end = table.index(b'\0', offset)
    return table[offset:end].decode('ascii')


class Object:
    def __init__(self, path, machine):
        data = path.read_bytes()
        if data[:5] != b'\x7fELF\x02' or data[5:7] not in (b'\x01\x01', b'\x02\x01'):
            raise ValueError('expected ELF64')
        endian = '<' if data[5] == 1 else '>'
        kind, arch = struct.unpack_from(endian + 'HH', data, 16)
        if (kind, arch) != (1, machine):
            raise ValueError(f'unexpected ELF type or architecture: {kind}, {arch}')
        offset = struct.unpack_from(endian + 'Q', data, 40)[0]
        size, count, strings = struct.unpack_from(endian + 'HHH', data, 58)
        entries = [struct.unpack_from(endian + 'IIQQQQIIQQ', data, offset + i * size) for i in range(count)]
        string_offset, string_size = entries[strings][4:6]
        names = data[string_offset : string_offset + string_size]
        self.sections = [
            Section(name_at(names, name), kind, flags, data[start : start + length], link, info)
            for name, kind, flags, _, start, length, link, info, _, _ in entries
        ]
        symbol_tables = {}
        for index, section in enumerate(self.sections):
            if section.kind != 2:
                continue
            names = self.sections[section.link].data
            symbol_tables[index] = [
                Symbol(name_at(names, name), info & 15, target, offset, size)
                for name, info, _, target, offset, size in struct.iter_unpack(endian + 'IBBHQQ', section.data)
            ]
        self.symbols = {symbol.name: symbol for table in symbol_tables.values() for symbol in table if symbol.kind == 2}
        self.relocations = {}
        for section in self.sections:
            if section.kind != 4:
                continue
            symbols = symbol_tables[section.link]
            self.relocations[section.info] = {
                address: (info & 0xFFFFFFFF, symbols[info >> 32], addend)
                for address, info, addend in struct.iter_unpack(endian + 'QQq', section.data)
            }

    def constant(self, symbol, addend):
        if not 0 < symbol.section < len(self.sections):
            raise ValueError(f'unresolved relocation: {symbol.name}')
        section = self.sections[symbol.section]
        offset = symbol.offset + addend
        if not section.name.startswith('.rodata.cst'):
            raise ValueError(f'unsupported constant section: {section.name}')
        size = int(section.name.removeprefix('.rodata.cst'))
        if size not in (4, 8, 16) or offset < 0 or offset + size > len(section.data) or offset % size:
            raise ValueError(f'invalid constant in {section.name} at {offset}')
        return section.data[offset : offset + size]
