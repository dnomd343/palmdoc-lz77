"""Read the sections, symbols, and RELA entries of an ELF object."""

import struct
from dataclasses import dataclass


@dataclass(frozen=True, slots=True)
class Section:
    name: str
    kind: int
    flags: int
    size: int
    data: bytes
    link: int
    info: int
    alignment: int


@dataclass(frozen=True, slots=True)
class Symbol:
    name: str
    kind: int
    section: int
    offset: int
    size: int


@dataclass(frozen=True, slots=True)
class ReadOnlySection:
    index: int
    data: bytes


def readonly_address(obj, symbol, addend, constants, *, min_alignment=1, max_alignment=32, literal_width=0):
    if not 0 < symbol.section < len(obj.sections):
        raise ValueError(f'unresolved read-only relocation: {symbol.name}')
    section = obj.sections[symbol.section]
    if section.kind != 1 or section.flags & 0xC07 != 0x2 or symbol.section in obj.relocated_sections:
        raise ValueError('expected unrelocated read-only constant data')
    offset = symbol.offset + addend
    if not 0 <= offset <= len(section.data) - max(literal_width, 1) or (literal_width and offset % literal_width):
        raise ValueError(f'data reference outside section or misaligned: {section.name}+{offset:#x}')
    alignment = section.alignment or 1
    if alignment > max_alignment or alignment & (alignment - 1):
        raise ValueError(f'unsupported data alignment: {section.name}: {alignment}')
    if literal_width in (4, 8, 16) and section.name == f'.rodata.cst{literal_width}':
        data = section.data[offset : offset + literal_width]
        label = constants.setdefault(data, f'pdlz77_const_{len(constants)}')
        return f'{label}<>(SB)'
    # Keep section identity, including offsets between objects. Go aligns
    # assembly globals by size, up to the target's maximum data alignment.
    data = ReadOnlySection(symbol.section, section.data.ljust(max(alignment, min_alignment), b'\0'))
    label = constants.setdefault(data, f'pdlz77_const_{len(constants)}')
    suffix = f'+{offset}' if offset else ''
    return f'{label}<>{suffix}(SB)'


def name_at(table, offset):
    end = table.index(b'\0', offset)
    return table[offset:end].decode('ascii')


class Object:
    def __init__(self, path, machine, *, encoding=None):
        data = path.read_bytes()
        if data[:4] != b'\x7fELF' or data[4:5] not in (b'\x01', b'\x02') or data[5:7] not in (b'\x01\x01', b'\x02\x01'):
            raise ValueError('expected ELF')
        if encoding is not None and tuple(data[4:6]) != encoding:
            raise ValueError('expected little-endian ELF64')
        wide = data[4] == 2
        if len(data) < (64 if wide else 52):
            raise ValueError('truncated ELF header')
        endian = '<' if data[5] == 1 else '>'
        kind, arch = struct.unpack_from(endian + 'HH', data, 16)
        if (kind, arch) != (1, machine):
            raise ValueError(f'unexpected ELF type or architecture: {kind}, {arch}')
        offset = struct.unpack_from(endian + ('Q' if wide else 'I'), data, 40 if wide else 32)[0]
        size, count, strings = struct.unpack_from(endian + 'HHH', data, 58 if wide else 46)
        layout = struct.Struct(endian + ('IIQQQQIIQQ' if wide else '10I'))
        end = offset + count * size
        if size != layout.size or not 0 < strings < count or end > len(data):
            raise ValueError('invalid ELF section table')
        entries = list(layout.iter_unpack(memoryview(data)[offset:end]))
        if any(start + length > len(data) for _, kind, _, _, start, length, *_ in entries if kind != 8):
            raise ValueError('ELF section extends past the end of the file')
        string_offset, string_size = entries[strings][4:6]
        names = data[string_offset : string_offset + string_size]
        self.sections = [
            Section(
                name_at(names, name),
                kind,
                flags,
                length,
                data[start : start + length] if kind != 8 else b'',
                link,
                info,
                alignment,
            )
            for name, kind, flags, _, start, length, link, info, alignment, _ in entries
        ]
        symbol_tables = {}
        for index, section in enumerate(self.sections):
            if section.kind != 2:
                continue
            names = self.sections[section.link].data
            if not wide:
                symbol_tables[index] = [
                    Symbol(name_at(names, name), info & 15, target, offset, size)
                    for name, offset, size, info, _, target in struct.iter_unpack(endian + 'IIIBBH', section.data)
                ]
                continue
            symbol_tables[index] = [
                Symbol(name_at(names, name), info & 15, target, offset, size)
                for name, info, _, target, offset, size in struct.iter_unpack(endian + 'IBBHQQ', section.data)
            ]
        self.symbols = {symbol.name: symbol for table in symbol_tables.values() for symbol in table if symbol.kind == 2}
        self.arm_mappings = {}
        if machine == 40:
            for table in symbol_tables.values():
                for symbol in table:
                    mapping = symbol.name.partition('.')[0]
                    if mapping in ('$a', '$d', '$t'):
                        self.arm_mappings.setdefault(symbol.section, {})[symbol.offset] = mapping
        self.rel_sections = {section.info for section in self.sections if section.kind == 9 and section.data}
        self.relocated_sections = {section.info for section in self.sections if section.kind in (4, 9) and section.data}
        self.relocations = {}
        for section in self.sections:
            if section.kind not in ((4,) if wide else (4, 9)):
                continue
            symbols = symbol_tables[section.link]
            relocations = self.relocations.setdefault(section.info, {})
            layout = 'QQq' if wide else 'IIi' if section.kind == 4 else 'II'
            bits = 32 if wide else 8
            relaxations = set()
            for address, info, *addend in struct.iter_unpack(endian + layout, section.data):
                kind = info & ((1 << bits) - 1)
                if machine == 243 and kind == 51 and info >> bits == 0 and addend == [0]:
                    # RELAX annotates the real relocation. Go resolves its
                    # own address sequences after the native code is lowered.
                    if address in relaxations:
                        raise ValueError(f'duplicate RISC-V RELAX annotation at {address:#x}')
                    relaxations.add(address)
                    continue
                if address in relocations:
                    raise ValueError(f'duplicate ELF relocation at {address:#x} in {self.sections[section.info].name}')
                relocations[address] = kind, symbols[info >> bits], addend[0] if addend else None
            if not relaxations <= relocations.keys():
                raise ValueError('RISC-V RELAX annotation without a relocation')
