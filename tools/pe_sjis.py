#!/usr/bin/env python3
"""Extract only high-confidence Japanese Shift-JIS strings from PE sections.

Usage: pe_sjis.py <Fgos.exe>

Requires the 'pefile' package (pip install pefile).
"""
import sys


def is_sjis_lead(b):
    return 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xFC


def is_sjis_trail(b):
    return (0x40 <= b <= 0x7E) or (0x80 <= b <= 0xFC)


def score_chars(chars):
    """Return fraction of chars that are real Japanese (kana/kanji)."""
    if not chars:
        return 0
    jp = 0
    for c in chars:
        if len(c) == 2:
            hi, lo = c
            if 0x82 <= hi <= 0x83:
                jp += 1        # kana
            elif 0x88 <= hi <= 0x9F:
                jp += 1       # kanji lvl 1
            elif 0xE0 <= hi <= 0xFC:
                jp += 1       # kanji lvl 2
    return jp / len(chars)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    import pefile
    pe = pefile.PE(sys.argv[1])
    for sec in pe.sections:
        name = sec.Name.rstrip(b'\x00').decode('ascii', 'replace')
        buf = sec.get_data()
        base = pe.OPTIONAL_HEADER.ImageBase + sec.VirtualAddress
        i, n = 0, len(buf)
        results = []
        while i < n:
            start = i
            chars = []
            while i < n:
                b = buf[i]
                if is_sjis_lead(b) and i + 1 < n and is_sjis_trail(buf[i + 1]):
                    chars.append(buf[i:i + 2]); i += 2
                elif 0x20 <= b < 0x7F or b in (0x0A,):
                    chars.append(bytes([b])); i += 1
                else:
                    break
            s = b''.join(chars)
            # count double-byte chars
            ndb = sum(1 for c in chars if len(c) == 2)
            if ndb >= 3 and score_chars(chars) >= 0.6:
                results.append((base + start, s.decode('cp932', 'replace')))
            i = max(i + 1, start + 1)
        if results:
            print(f'===== {name} ({len(results)} strings) =====')
            for addr, txt in results:
                t = txt.replace('\n', '\\n')
                if len(t) > 200:
                    t = t[:200] + '...'
                print(f'{addr:#010x}  {t}')


if __name__ == '__main__':
    main()
