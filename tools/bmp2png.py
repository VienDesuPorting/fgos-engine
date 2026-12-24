#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""bmp2png.py — батч-конвертация извлечённых BMP движка FGOS в PNG.

Заглушки 1x1 пропускаются. Нужен Pillow. Для извлечения с конвертацией
«за один заход» Pillow не нужен: fgf_extract.py --png пишет PNG встроенным
энкодером — этот скрипт для каталогов BMP, уже извлечённых отдельно.

Использование:
    bmp2png.py <src_base> <out_base> [подкаталог ...]

    bmp2png.py fgf_out fgf_png            # все подкаталоги fgf_out
    bmp2png.py fgf_out fgf_png 16Bit 8Bit # только указанные
"""
import argparse
import glob
import os
import struct
import sys

from PIL import Image


def convert_dir(src, dst, skip_stub=True):
    os.makedirs(dst, exist_ok=True)
    n = 0
    for p in sorted(glob.glob(os.path.join(src, '*.bmp'))
                    + glob.glob(os.path.join(src, '*.BMP'))):
        d = open(p, 'rb').read()
        w, h = struct.unpack_from('<ii', d, 18)
        if skip_stub and w <= 1 and h <= 1:
            continue
        im = Image.open(p)
        im.save(os.path.join(dst,
                             os.path.basename(p).rsplit('.', 1)[0] + '.png'))
        n += 1
    return n


def main():
    ap = argparse.ArgumentParser(
        description='Батч-конвертация BMP -> PNG (заглушки 1x1 пропускаются)')
    ap.add_argument('src_base', metavar='src_base',
                    help='базовый каталог с подкаталогами BMP')
    ap.add_argument('out_base', metavar='out_base',
                    help='базовый выходной каталог (зеркаит структуру src)')
    ap.add_argument('dirs', nargs='*',
                    help='подкаталоги (по умолчанию все каталоги src_base)')
    a = ap.parse_args()
    if not os.path.isdir(a.src_base):
        sys.exit(f'{a.src_base}: нет такого каталога')
    dirs = a.dirs or sorted(d for d in os.listdir(a.src_base)
                            if os.path.isdir(os.path.join(a.src_base, d)))
    if not dirs:
        sys.exit(f'{a.src_base}: нет подкаталогов')
    total = 0
    for d in dirs:
        src = os.path.join(a.src_base, d)
        if not os.path.isdir(src):
            sys.exit(f'{src}: нет такого каталога')
        n = convert_dir(src, os.path.join(a.out_base, d))
        total += n
        print(f'{d}: {n} PNG')
    print(f'итого: {total} PNG -> {a.out_base}/')


if __name__ == '__main__':
    main()
