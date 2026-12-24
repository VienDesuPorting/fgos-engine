#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
fgos_tool.py — инструментарий для реверса игр на движке FGOS (FlyingShine GOS).
Протестировано на Sadistic Medicine (1998). Требует Python 3.8+;
PNG-конвертация — встроенный энкодер fgf_extract.py, Pillow не нужен.

Форматы (результаты реверса Fgos.exe):

  .PSF — скрипты. НЕ байткод: исходный текст сценарного языка в CP932,
         побитово инвертированный (каждый байт XOR 0xFF, см. Fgos.exe@0x406AC8:
         цикл `not dl`). Движок компилирует их на лету (класс CFgosCompiler).

  .FGF — архив графики. Заголовок фиксированной длины 0x13A14 байт:
           0x0000  DWORD  число записей
           0x04B4  DWORD  sizes[count]            — размеры записей
           0x0960  char   names[count][0x104]     — DWORD 0 + имя (NUL-padded, поле 0x100)
           0x13A14 данные: склеенные BMP-файлы (запись i начинается с кумулятивной суммы sizes)
         16Bit/*.fgf — 24-битные BMP 640x394; 8Bit/*.fgf — 8-битные BMP с палитрой.

  System/*.SAV — сейвы с сигнатурами "FGOS SYSTEM/CLEAR/CG DATA FILE V1.0".

Подкоманды:
  psf-decode <in.psf|dir> <out.txt|dir>   — декодировать PSF -> текст (UTF-8)
  psf-encode <in.txt|dir> <out.psf|dir>   — упаковать текст обратно в PSF (для модов)
  psf-analyze <script_dir> <out_dir>      — карта переходов/выборов/переменных
  fgf-list <in.fgf>                       — показать оглавление архива
  fgf-extract <in.fgf> <out_dir>          — извлечь все BMP (в out_dir/<архив>/)
  fgf-extract <in.fgf> <out_dir> --png    — извлечь и конвертировать в PNG
                                           (реализация и полный CLI — в
                                           fgf_extract.py; Pillow не нужен)
  selftest <game_dir>                     — roundtrip-тест декодер+энкодер на всех PSF
"""
import os, re, sys, struct, glob, argparse

# ---------------------------------------------------------------- PSF ------

def psf_decode_bytes(raw: bytes) -> bytes:
    return bytes(b ^ 0xFF for b in raw)

def psf_encode_bytes(txt: bytes) -> bytes:
    return bytes(b ^ 0xFF for b in txt)

def psf_decode_file(src, dst):
    raw = open(src, 'rb').read()
    text = psf_decode_bytes(raw).decode('cp932')
    # нормализуем переводы строк: движок съедает \r\n -> \0\0; сохраняем \n
    text = text.replace('\r\n', '\n')
    with open(dst, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)

def psf_encode_file(src, dst):
    text = open(src, 'r', encoding='utf-8').read()
    if '\x00' in text:
        raise ValueError('текст содержит NUL — в PSF этого быть не должно')
    data = text.replace('\n', '\r\n').encode('cp932')
    with open(dst, 'wb') as f:
        f.write(psf_encode_bytes(data))

def _map(in_path, out_path, func, in_ext, out_ext):
    """Применить func ко всем файлам (файл или каталог)."""
    if os.path.isdir(in_path):
        os.makedirs(out_path, exist_ok=True)
        n = 0
        for p in sorted(glob.glob(os.path.join(in_path, '*' + in_ext))):
            func(p, os.path.join(out_path,
                os.path.basename(p)[:-len(in_ext)] + out_ext))
            n += 1
        return n
    func(in_path, out_path)
    return 1

# --------------------------------------------------------------- FGF -------
# Реализация FGF вынесена в fgf_extract.py (полноценный CLI: --png без
# Pillow, --list с геометрией, --filter, --skip-stub, несколько архивов).
# Здесь — тонкие обёртки, чтобы сохранить интерфейс подкоманд и selftest.

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fgf_extract import (FgfError, extract_archive,           # noqa: E402
                         list_archive, parse_fgf as _parse_fgf)

def fgf_parse(path):
    """Совместимость: -> (blob, [(name, off, size)])."""
    blob, entries = _parse_fgf(path)
    return blob, [(e.name, e.off, e.size) for e in entries]

def fgf_list(path):
    list_archive(path)

def fgf_extract(path, outdir, png=False):
    # NB: с версии 18e вывод — в подкаталог outdir/<имя архива>/,
    # PNG пишется встроенным энкодером (Pillow больше не нужен).
    s = extract_archive(path, outdir, png=png)
    return s['extracted']

# --------------------------------------------------------------- selftest --

def selftest(game_dir):
    script_dir = os.path.join(game_dir, 'script')
    assert os.path.isdir(script_dir), 'нет каталога script/'
    import tempfile
    tmp = tempfile.mkdtemp(prefix='fgos_rt_')
    n = ok = 0
    for p in sorted(glob.glob(os.path.join(script_dir, '*.psf'))):
        base = os.path.basename(p)
        txt = os.path.join(tmp, base + '.txt')
        psf = os.path.join(tmp, base + '.new')
        psf_decode_file(p, txt)
        psf_encode_file(txt, psf)
        orig, new = open(p, 'rb').read(), open(psf, 'rb').read()
        # допускаем разницу только в завершающих переводах строк
        if orig == new or orig.rstrip(b'\x0d\x0a') == new.rstrip(b'\x0d\x0a'):
            ok += 1
        else:
            print(f'  MISMATCH {base}: {len(orig)} vs {len(new)}')
        n += 1
    print(f'PSF roundtrip: {ok}/{n} файлов совпали побайтно')
    # psf_translate: extract -> rebuild(пустые переводы) -> байт-в-байт
    # (out_dir — ПОЛНЫЙ каталог: упомянутые в переводе
    # репакятся, безтекстовые роутеры копируются байт-в-байт — движок
    # прыгает и в них, напр. start.psf)
    try:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import psf_translate
        tf = os.path.join(tmp, 'translation.txt')
        outd = os.path.join(tmp, 'rebuilt')
        n_blocks = psf_translate.extract([script_dir], tf)
        psf_translate.rebuild(script_dir, tf, outd, 'cp932')
        tr_n = tr_ok = 0
        for name in os.listdir(outd):
            if not name.endswith('.psf'):
                continue
            tr_n += 1
            if open(os.path.join(script_dir, name), 'rb').read() == \
               open(os.path.join(outd, name), 'rb').read():
                tr_ok += 1
        if tr_ok == tr_n == n:
            print(f'psf_translate roundtrip: {tr_ok}/{tr_n} побайтно '
                  f'({n_blocks} блоков; полный каталог: с текстом '
                  f'репакнуты + безтекстовые скопированы)')
        else:
            print(f'psf_translate roundtrip: ОШИБКА {tr_ok}/{tr_n} '
                  f'(ожидалось {n})')
        # split-режим: выход-каталог = по одному .txt на
        # .psf; rebuild принимает каталог .txt (load_translations)
        tdir = os.path.join(tmp, 'txt_dir')
        n_split = psf_translate.extract([script_dir], tdir)
        n_txt = len([f for f in os.listdir(tdir) if f.endswith('.txt')])
        outd2 = os.path.join(tmp, 'rebuilt_dir')
        psf_translate.rebuild(script_dir, tdir, outd2, 'cp932')
        d_n = len([f for f in os.listdir(outd2) if f.endswith('.psf')])
        d_ok = sum(
            1 for name in os.listdir(outd2) if name.endswith('.psf')
            and open(os.path.join(script_dir, name), 'rb').read() ==
            open(os.path.join(outd2, name), 'rb').read())
        if d_ok == d_n == n and n_split == n_blocks:
            print(f'split extract: {n_txt} .txt по числу psf с текстом, '
                  f'rebuild из каталога {d_ok}/{d_n} побайтно '
                  f'(+{n - n_txt} безтекстовых скопированы)')
        else:
            print(f'split extract: ОШИБКА ({n_txt} .txt, {d_ok}/{d_n}, '
                  f'{n_split} vs {n_blocks} блоков)')
    except ImportError as e:
        print(f'psf_translate: {e} — пропуск')
    # FGF: проверяем структуру всех архивов
    for sub in ('16Bit', '8Bit'):
        d = os.path.join(game_dir, sub)
        if not os.path.isdir(d):
            continue
        for p in sorted(glob.glob(os.path.join(d, '*.fgf'))):
            f, entries = fgf_parse(p)
            valid = sum(1 for _, o, _ in entries if f[o:o + 2] == b'BM')
            print(f'{sub}/{os.path.basename(p)}: {len(entries)} записей, {valid} BMP')
    print('selftest завершён')

# ---------------------------------------------------------------- main -----

def main():
    ap = argparse.ArgumentParser(description='Инструменты реверса движка FGOS')
    sub = ap.add_subparsers(dest='cmd', required=True)

    p = sub.add_parser('psf-decode'); p.add_argument('src'); p.add_argument('dst')
    p = sub.add_parser('psf-encode'); p.add_argument('src'); p.add_argument('dst')

    p = sub.add_parser('fgf-list'); p.add_argument('fgf')
    p = sub.add_parser('fgf-extract'); p.add_argument('fgf'); p.add_argument('outdir')
    p.add_argument('--png', action='store_true')

    p = sub.add_parser('selftest'); p.add_argument('game_dir')
    sub.add_parser('psf-analyze', help='перенесён в tools/psf_analyze.py')

    a = ap.parse_args()
    if a.cmd == 'psf-decode':
        print(f'декодировано: {_map(a.src, a.dst, psf_decode_file, ".psf", ".txt")}')
    elif a.cmd == 'psf-encode':
        print(f'закодировано: {_map(a.src, a.dst, psf_encode_file, ".txt", ".psf")}')
    elif a.cmd == 'fgf-list':
        fgf_list(a.fgf)
    elif a.cmd == 'fgf-extract':
        print(f'извлечено: {fgf_extract(a.fgf, a.outdir, a.png)}')
    elif a.cmd == 'selftest':
        selftest(a.game_dir)
    elif a.cmd == 'psf-analyze':
        raise SystemExit('анализатор вынесен в tools/psf_analyze.py')

if __name__ == '__main__':
    main()
