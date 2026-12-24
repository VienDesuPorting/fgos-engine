#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""pd_unpack.py — распаковка/упаковка архивов PackPlus/PackOnly (*.pd)
Cross†Channel.

Формат (script.pd и se.pd; подтверждён эталонной реализацией AE - VN Tools,
unit AA_PD_CrossChannel.pas от dsp2003, © 2007-2014 WinKiller Studio,
по документации Edward Keyes / insani, sekai.insani.org; детали —
FORMATS.md §10.1):

  0x00         сигнатура "PackPlus" или "PackOnly" + 56 нулей до 0x40
  0x40         u64 количество записей
  0x48+i*0x90  запись i:
                 +0x00  имя файла (C-строка, поле 0x80 = 128 байт)
                 +0x80  u64 смещение данных
                 +0x88  u64 размер данных

Данные без сжатия; обфускация определяется сигнатурой: PackPlus = XOR 0xFF
всей нагрузки (текст CP932 в script.pd — как .psf движка FGOS у Sadistic
Medicine), PackOnly = без XOR (ogg в se.pd). Две раскладки данных:

  original  оригинальный пакер FlyingShine: область таблицы фиксирована на
            16384 записи (0x48 + 16384*0x90 = 0x240048), данные всегда с
            0x240048, сплошные в порядке таблицы (оба архива игры так
            устроены; хвост таблицы — нули);
  compact   AnimED (SA_PD) пишет данные сразу за таблицей (0x48+N*0x90).

Читатель берёт смещения из таблицы, поэтому понимает обе раскладки.

Использование:
  распаковка: pd_unpack.py <файл.pd> [каталог] [--no-xor|--xor]
  упаковка:   pd_unpack.py --pack <каталог> <выход.pd>
                 [--sig PackPlus|PackOnly] [--layout original|compact]
                 [--order <манифест>]

XOR при распаковке — по сигнатуре, флаги переопределяют. Сигнатура при
упаковке — --sig, иначе авто: все файлы .dsf/.def → PackPlus, иначе
PackOnly. Порядок записей — сортировка по каталогу; --order берёт порядок
из манифеста (по одному имени файла в строке). Выход 0 — успех.
"""
import os
import sys

STRIDE = 0x90
NAME_OFF = 0x48
TABLE_SLOTS = 16384                              # фиксированная область
DATA_START_ORIG = NAME_OFF + TABLE_SLOTS * STRIDE  # 0x240048


def parse(data):
    """(сигнатура, [(имя, offset, size)]) + проверки целостности."""
    sig = data[:8]
    if sig not in (b"PackPlus", b"PackOnly"):
        raise SystemExit("pd_unpack: неизвестная сигнатура %r (ожидались "
                         "PackPlus/PackOnly)" % sig)
    count = int.from_bytes(data[0x40:0x48], "little")
    entries = []
    for i in range(count):
        base = NAME_OFF + i * STRIDE
        if base + STRIDE > len(data):
            raise SystemExit("pd_unpack: таблица записей вылезает за файл "
                             "(запись %d)" % i)
        name = data[base:base + 0x80].split(b"\0")[0].decode("ascii",
                                                              "replace")
        off = int.from_bytes(data[base + 0x80:base + 0x88], "little")
        size = int.from_bytes(data[base + 0x88:base + 0x90], "little")
        if not name or off + size > len(data) or size == 0:
            raise SystemExit("pd_unpack: битая запись %d: %r off=0x%x size=0x%x"
                             % (i, name, off, size))
        entries.append((name, off, size))
    return sig, entries


def unpack(path, out, xor_override):
    data = open(path, "rb").read()
    sig, entries = parse(data)
    xor = xor_override if xor_override is not None else sig == b"PackPlus"
    offs = sorted(e[1] for e in entries)
    covered = sum(e[2] for e in entries)
    print("pd_unpack: сигнатура %s, %d записей, данные с 0x%x, покрыто %d "
          "байт, XOR: %s"
          % (sig.decode(), len(entries), offs[0], covered,
             "да" if xor else "нет"))
    os.makedirs(out, exist_ok=True)
    for name, off, size in entries:
        raw = data[off:off + size]
        if xor:
            raw = bytes(b ^ 0xFF for b in raw)
        with open(os.path.join(out, name), "wb") as f:
            f.write(raw)
    print("pd_unpack: %s -> %s (%d файлов)" % (path, out, len(entries)))


def pack(indir, outpath, sig, layout, order_file):
    if sig not in ("PackPlus", "PackOnly"):
        raise SystemExit("pd_unpack: --sig ждёт PackPlus или PackOnly")
    if layout not in ("original", "compact"):
        raise SystemExit("pd_unpack: --layout ждёт original или compact")

    if order_file:
        names = [l.rstrip("\r\n") for l in open(order_file, encoding="ascii")]
        names = [n for n in names if n]
    else:
        names = sorted(n for n in os.listdir(indir)
                       if os.path.isfile(os.path.join(indir, n)))
    if not names:
        raise SystemExit("pd_unpack: пустой набор файлов для упаковки")

    blobs = []
    for n in names:
        path = os.path.join(indir, n)
        if not os.path.isfile(path):
            raise SystemExit("pd_unpack: из манифеста нет файла %r" % n)
        nb = n.encode("ascii", "strict") if len(n) <= 128 else None
        if nb is None:
            raise SystemExit("pd_unpack: имя длиннее 128 байт: %r" % n)
        blobs.append((nb, open(path, "rb").read()))

    count = len(blobs)
    xor = sig == "PackPlus"
    data_start = (DATA_START_ORIG if layout == "original"
                  else NAME_OFF + count * STRIDE)
    if layout == "original" and count > TABLE_SLOTS:
        raise SystemExit("pd_unpack: %d записей не влезают в фиксированную "
                         "таблицу original-раскладки (%d слотов)"
                         % (count, TABLE_SLOTS))

    with open(outpath, "wb") as f:
        f.write(sig.encode("ascii") + b"\0" * 56 + count.to_bytes(8, "little"))
        off = data_start
        for nb, blob in blobs:
            f.write(nb.ljust(0x80, b"\0")
                    + off.to_bytes(8, "little")
                    + len(blob).to_bytes(8, "little"))
            off += len(blob)
        f.write(b"\0" * (data_start - (NAME_OFF + count * STRIDE)))
        for _, blob in blobs:
            f.write(bytes(b ^ 0xFF for b in blob) if xor else blob)
    print("pd_pack: %d файлов из %s -> %s (сигнатура %s, раскладка %s, "
          "данные с 0x%x, XOR: %s)"
          % (count, indir, outpath, sig, layout, data_start,
             "да" if xor else "нет"))


def main():
    argv = sys.argv[1:]
    if "--pack" in argv:
        argv.remove("--pack")
        opts = {"--sig": None, "--layout": None, "--order": None}
        positional = []
        i = 0
        while i < len(argv):
            a = argv[i]
            if a in opts:
                if i + 1 >= len(argv):
                    raise SystemExit("pd_unpack: %s требует значение" % a)
                opts[a] = argv[i + 1]
                i += 2
            else:
                positional.append(a)
                i += 1
        if len(positional) != 2:
            raise SystemExit("использование: pd_unpack.py --pack <каталог> "
                             "<выход.pd> [--sig ...] [--layout ...] "
                             "[--order ...]")
        indir, outpath = positional
        sig = opts["--sig"]
        if sig is None:
            exts = {os.path.splitext(n)[1].lower() for n in os.listdir(indir)}
            sig = ("PackPlus" if exts <= {".dsf", ".def"} and exts
                   else "PackOnly")
            print("pd_pack: сигнатура авто: %s" % sig)
        layout = opts["--layout"] or "original"
        pack(indir, outpath, sig, layout, opts["--order"])
        return

    flags = [a for a in argv if a in ("--no-xor", "--xor")]
    args = [a for a in argv if a not in ("--no-xor", "--xor")]
    if len(flags) > 1:
        raise SystemExit("pd_unpack: --xor и --no-xor взаимоисключающи")
    if not 1 <= len(args) <= 2:
        raise SystemExit("использование: pd_unpack.py <файл.pd> "
                         "[каталог] [--no-xor|--xor] | --pack <каталог> "
                         "<выход.pd> [...]")
    path = args[0]
    out = args[1] if len(args) == 2 else \
        os.path.splitext(os.path.basename(path))[0] + "_unpacked"
    xor_override = None
    if flags:
        xor_override = flags[0] == "--xor"
    unpack(path, out, xor_override)


if __name__ == "__main__":
    main()
