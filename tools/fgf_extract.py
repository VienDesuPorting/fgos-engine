#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""fgf_extract.py — извлечение графики из архивов .FGF (движок FGOS).

Формат (реверс Fgos.exe, см. docs/FORMATS.md §5): заголовок фиксированной
длины 0x13A14 байт, затем склеенные BMP-файлы:
    0x0000  DWORD  число записей
    0x04B4  DWORD  sizes[count]            — размеры записей
    0x0960  char   names[count][0x104]     — DWORD 0 + имя (NUL-padded)
    0x13A14 данные (запись i — с кумулятивной суммы sizes)

16Bit/*.fgf — 24-битные BMP; 8Bit/*.fgf — 8-битные с палитрой 256 цветов.
Варианты в ассетах: BI_RGB (без сжатия), высота любого знака
(bottom-up/top-down) — декодер повторяет engine/src/bmp.cpp.

PNG-конвертация встроенная (zlib + минимальный энкодер): Pillow не нужен.

Примеры:
    fgf_extract.py --list system.fgf
    fgf_extract.py 16Bit/*.fgf -o out
    fgf_extract.py --png system.fgf -o out
    fgf_extract.py --png --keep-bmp --filter 'sf-0*' event.fgf -o out
"""
import argparse
import fnmatch
import os
import re
import struct
import sys
import zlib

FGF_DATA_START = 0x13A14
FGF_SIZES_OFF = 0x4B4
FGF_NAMES_OFF = 0x960
FGF_NAME_STRIDE = 0x104
FGF_MAX_ENTRIES = 299          # (0x960-0x4B4)//4 == (0x13A14-0x960)//0x104


class FgfError(Exception):
    pass


class Entry:
    __slots__ = ('index', 'name', 'off', 'size')

    def __init__(self, index, name, off, size):
        self.index, self.name, self.off, self.size = index, name, off, size


def parse_fgf(path):
    """-> (blob, [Entry...]); проверяет счётчик и границы файла."""
    blob = open(path, 'rb').read()
    if len(blob) < FGF_DATA_START:
        raise FgfError(f'{path}: файл короче заголовка ({len(blob)} < 0x13A14)')
    count = struct.unpack_from('<I', blob, 0)[0]
    if count == 0 or count > FGF_MAX_ENTRIES:
        raise FgfError(f'{path}: подозрительное число записей {count}')
    entries, off = [], FGF_DATA_START
    for i in range(count):
        size = struct.unpack_from('<I', blob, FGF_SIZES_OFF + 4 * i)[0]
        noff = FGF_NAMES_OFF + i * FGF_NAME_STRIDE + 4
        name = blob[noff:noff + 0x100].split(b'\x00')[0]
        name = name.decode('ascii', 'replace')
        if not name or '/' in name or '\\' in name or name.startswith('.'):
            raise FgfError(f'{path}: запись {i}: плохое имя {name!r}')
        entries.append(Entry(i, name, off, size))
        off += size
    if off > len(blob):
        raise FgfError(f'{path}: записи выходят за конец файла '
                       f'({off} > {len(blob)})')
    return blob, entries


# ------------------------------------------------------------- BMP ---------

def bmp_info(data):
    """-> (w, h_signed, bpp, compression, off_bits, hdr_size) | None."""
    if len(data) < 54 or data[:2] != b'BM':
        return None
    off_bits, hdr_size = struct.unpack_from('<II', data, 10)
    w, h = struct.unpack_from('<ii', data, 18)
    planes, bpp = struct.unpack_from('<HH', data, 26)
    compression = struct.unpack_from('<I', data, 30)[0]
    if planes != 1 or hdr_size < 40:
        return None
    return w, h, bpp, compression, off_bits, hdr_size


def bmp_geometry(data):
    """Строка 'WxH bpp' для --list; стабы помечаются."""
    info = bmp_info(data)
    if info is None:
        return '—'
    w, h, bpp, comp = info[0], info[1], info[2], info[3]
    tag = ' (stub)' if abs(w) <= 1 or abs(h) <= 1 else ''
    comp_s = '' if comp == 0 else f' comp={comp}'
    return f'{abs(w)}x{abs(h)} {bpp}bpp{comp_s}{tag}'


def decode_bmp(data):
    """BMP (BI_RGB, 8/24/32bpp) -> (w, h, 'RGB'|'RGBA', bytes).

    Порт engine/src/bmp.cpp: 8bpp — палитра сразу за заголовком (BGRA-
    квадплеты), 24bpp — BGR, 32bpp — BGRX; h<0 — top-down. ValueError —
    на не-BMP/битом файле.
    """
    info = bmp_info(data)
    if info is None:
        raise ValueError('не BMP (нет сигнатуры BM)')
    w, h, bpp, comp, off_bits, hdr_size = info
    if comp != 0:
        raise ValueError(f'сжатие {comp} не поддерживается (только BI_RGB)')
    if w <= 0 or h == 0:
        raise ValueError(f'плохая геометрия {w}x{h}')
    height = abs(h)
    row_bytes = (w * bpp + 31) // 32 * 4
    if off_bits + row_bytes * height > len(data):
        raise ValueError(f'таблица пикселей обрезана ({len(data)} байт)')
    bottom_up = h > 0
    out = bytearray()
    if bpp in (24, 32):
        # per-row channel work via bytearray slicing (C speed): a per-pixel
        # Python loop would take minutes on the 127 MB event.fgf
        px = bpp // 8
        for y in range(height):
            sy = height - 1 - y if bottom_up else y
            base = off_bits + row_bytes * sy
            line = bytearray(data[base:base + w * px])
            line[0::3 if px == 3 else 4], line[2::3 if px == 3 else 4] = \
                line[2::3 if px == 3 else 4], line[0::3 if px == 3 else 4]  # BGR -> RGB
            if px == 4:
                line[3::4] = b'\xff' * w          # reserved byte -> opaque A
            out += line
        return w, height, 'RGBA' if px == 4 else 'RGB', bytes(out)
    if bpp == 8:
        pal_off = 14 + hdr_size
        pal_n = min(256, (off_bits - pal_off) // 4)
        if pal_n < 1 or pal_off + pal_n * 4 > len(data):
            raise ValueError('палитра отсутствует/обрезана')
        pal = []
        for i in range(pal_n):
            b, g, r = data[pal_off + i * 4:pal_off + i * 4 + 3]
            pal.append((r, g, b))
        for y in range(height):
            sy = height - 1 - y if bottom_up else y
            row = data[off_bits + row_bytes * sy:
                       off_bits + row_bytes * sy + w]
            for x in range(w):
                out += bytes(pal[row[x]])
        return w, height, 'RGB', bytes(out)
    raise ValueError(f'{bpp} bpp не встречается в ассетах FGOS')


# ------------------------------------------------------------- PNG ---------

def write_png(path, w, h, mode, raw):
    """Минимальный PNG-энкодер (filter 0, zlib): RGB (type 2) / RGBA (6)."""
    color_type = 2 if mode == 'RGB' else 6
    stride = 3 if mode == 'RGB' else 4

    def chunk(ctype, payload):
        return (struct.pack('>I', len(payload)) + ctype + payload +
                struct.pack('>I', zlib.crc32(ctype + payload) & 0xFFFFFFFF))

    ihdr = struct.pack('>IIBBBBB', w, h, 8, color_type, 0, 0, 0)
    scan = bytearray()
    for y in range(h):
        scan.append(0)                       # filter type: None
        scan += raw[y * w * stride:(y + 1) * w * stride]
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', ihdr))
        f.write(chunk(b'IDAT', zlib.compress(bytes(scan), 9)))
        f.write(chunk(b'IEND', b''))


def bmp_to_png(bmp_data, png_path):
    """Декодировать BMP и записать PNG; -> (w, h) или бросить ValueError."""
    w, h, mode, raw = decode_bmp(bmp_data)
    write_png(png_path, w, h, mode, raw)
    return w, h


# ----------------------------------------------------------- extract -------

def safe_name(name):
    """Имя записи -> имя файла (имена в архивах уже ASCII, но проверим)."""
    return re.sub(r'[^A-Za-z0-9._-]', '_', name)


def is_stub(data):
    info = bmp_info(data)
    if info is None:
        return False
    w, h = info[0], info[1]
    return abs(w) <= 1 or abs(h) <= 1


def extract_archive(path, outdir, png=False, keep_bmp=False, skip_stub=False,
                    flt=None, verbose=False):
    """Извлечь один архив в outdir/<stem>/; -> dict со статистикой."""
    blob, entries = parse_fgf(path)
    stem = safe_name(os.path.splitext(os.path.basename(path))[0])
    dest = os.path.join(outdir, stem)
    os.makedirs(dest, exist_ok=True)
    stats = dict(total=len(entries), extracted=0, png=0, stubs=0,
                 skipped=0, nonbmp=0, errors=[])
    for e in entries:
        if flt and not fnmatch.fnmatch(e.name.lower(), flt):
            stats['skipped'] += 1
            continue
        data = blob[e.off:e.off + e.size]
        if len(data) != e.size:
            stats['errors'].append(f'{e.name}: обрезана ({len(data)}/{e.size})')
            continue
        if skip_stub and is_stub(data):
            stats['stubs'] += 1
            continue
        out = os.path.join(dest, safe_name(e.name))
        with open(out, 'wb') as f:
            f.write(data)
        stats['extracted'] += 1
        if verbose:
            print(f'    {e.name}  {e.size:8d}  {bmp_geometry(data)}')
        if not png:
            continue
        if bmp_info(data) is None:
            stats['nonbmp'] += 1
            continue
        png_path = os.path.splitext(out)[0] + '.png'
        try:
            bmp_to_png(data, png_path)
            stats['png'] += 1
            if not keep_bmp:
                os.remove(out)
        except ValueError as err:
            stats['errors'].append(f'{e.name}: PNG не записан — {err}')
    return stats


def list_archive(path):
    """Печать оглавления архива; -> число записей."""
    blob, entries = parse_fgf(path)
    print(f'{path}: {len(entries)} записей')
    for e in entries:
        data = blob[e.off:e.off + e.size]
        print(f'{e.index:4d}  {e.off:#010x}  {e.size:8d}  '
              f'{bmp_geometry(data):<22s}  {e.name}')
    return len(entries)


def main(argv=None):
    ap = argparse.ArgumentParser(
        description='Извлечение BMP из архивов .FGF (движок FGOS) '
                    'с опциональной конвертацией в PNG (без Pillow).',
        epilog="примеры:  fgf_extract.py --list system.fgf\n"
               "          fgf_extract.py --png 16Bit/*.fgf -o out")
    ap.add_argument('archives', nargs='+', metavar='АРХИВ',
                    help='.fgf-архив(и); поддерживаются glob-маски оболочки')
    ap.add_argument('-o', '--outdir', default='fgf_out', metavar='КАТАЛОГ',
                    help='выходной каталог (по умолчанию fgf_out); каждый '
                         'архив — в свой подкаталог')
    ap.add_argument('--png', action='store_true',
                    help='конвертировать BMP в PNG (BMP удаляются, '
                         'если не указан --keep-bmp)')
    ap.add_argument('--keep-bmp', action='store_true',
                    help='с --png: оставить и исходные BMP')
    ap.add_argument('--skip-stub', action='store_true',
                    help='не извлекать записи-заглушки (1x1)')
    ap.add_argument('--filter', metavar='МАСКА',
                    help="извлекать только совпадающие имена "
                         "(fnmatch, напр. 'sf-0*' или '*.bmp')")
    ap.add_argument('--list', action='store_true',
                    help='показать оглавление и выйти')
    ap.add_argument('-v', '--verbose', action='store_true',
                    help='печатать каждую запись')
    a = ap.parse_args(argv)

    flt = a.filter.lower() if a.filter else None
    if a.list:
        n = 0
        for path in a.archives:
            try:
                n += list_archive(path)
            except FgfError as err:
                print(f'ОШИБКА: {err}', file=sys.stderr)
                return 1
        print(f'итого записей: {n}')
        return 0

    grand = dict(archives=0, extracted=0, png=0, stubs=0, skipped=0)
    for path in a.archives:
        try:
            s = extract_archive(path, a.outdir, png=a.png, keep_bmp=a.keep_bmp,
                                skip_stub=a.skip_stub, flt=flt, verbose=a.verbose)
        except FgfError as err:
            print(f'ОШИБКА: {err}', file=sys.stderr)
            return 1
        grand['archives'] += 1
        for k in ('extracted', 'png', 'stubs', 'skipped'):
            grand[k] += s[k]
        stem = safe_name(os.path.splitext(os.path.basename(path))[0])
        line = (f"{path}: {s['total']} записей -> {s['extracted']} извлечено"
                f" в {os.path.join(a.outdir, stem)}/")
        if a.png:
            line += f", PNG: {s['png']}"
        if s['stubs']:
            line += f", стабов пропущено: {s['stubs']}"
        if s['skipped']:
            line += f", отфильтровано: {s['skipped']}"
        if s['nonbmp']:
            line += f", не-BMP: {s['nonbmp']}"
        print(line)
        for err in s['errors']:
            print(f'  !! {err}', file=sys.stderr)
    print(f"итого: {grand['archives']} архивов, {grand['extracted']} файлов"
          f"{f', {grand['png']} PNG' if a.png else ''}")
    return 0


if __name__ == '__main__':
    sys.exit(main())
