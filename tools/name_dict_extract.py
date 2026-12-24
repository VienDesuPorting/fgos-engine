#!/usr/bin/env python3
"""Extract the name-entry kanji dictionary from Fgos.exe (v2, chains).

Usage:
    name_dict_extract.py <Fgos.exe>                # validation dump
    name_dict_extract.py <Fgos.exe> --export [engine/src/name_dict.h]

The --export path defaults to engine/src/name_dict.h in the repo layout;
the header is generated verbatim (the checked-in file says DO NOT EDIT).

0x40db60 maps a flat dictionary index to a JIS code: groups (50 lengths
@0x421160, bases @0x4210f8) partition the flat space; each group is a
contiguous JIS range starting at its base. Where the range crosses a JIS
row end (0x..7E -> 0x..21 of the next row) the group's case chain supplies
(threshold, next-row base) segments. A case body is:

    cmp eax,T1 ;  jl NEXT ;  mov ecx,B1 ; lea esi,[eax-T1] ; ret
    NEXT: cmp eax,T2 ; jl NEXT2 ; ... ; DEFAULT: lea eax,[ecx+esi] ; ret

so each jump-table entry is a descending staircase of segments, and the
default tail is base+offset. The JIS code is converted to CP932 by the
port of 0x40dae0. Result must cover JIS 0x3021..0x4F7E exactly once.
"""
import os
import struct
import sys

if len(sys.argv) < 2:
    sys.exit(__doc__)
EXE = sys.argv[1]
DEFAULT_HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              '..', 'engine', 'src', 'name_dict.h')
data = open(EXE, 'rb').read()
SECT = [(0x401000, 0x1c040, 0x400), (0x41e000, 0x1228, 0x1c600),
        (0x420000, 0x8238, 0x1da00)]


def off(va):
    for sva, size, fo in SECT:
        if sva <= va < sva + size:
            return fo + (va - sva)
    raise ValueError(hex(va))


def jis2cp932(code):
    hi = (code >> 8) & 0xFF
    lo = code & 0xFF
    if hi & 1:
        t = (lo + 0x1F) & 0xFF
        if t >= 0x7F:
            t += 1
    else:
        t = (lo + 0x7E) & 0xFF
    h = ((hi - 0x21) >> 1) & 0xFF
    h = (h - 0x7F) & 0xFF
    if h >= 0xA0:
        h = (h + 0x40) & 0xFF
    return (h << 8) | t


def parse_chain(addr):
    """Follow a case staircase: [(T1,B1), (T2,B2), ...] (descending T)."""
    segs = []
    while True:
        o = off(addr)
        b = data[o:o + 16]
        if b[0] == 0x8D and b[1] == 0x04 and b[2] == 0x31:  # lea eax,[ecx+esi]
            return segs  # default tail reached
        if b[0] == 0x83 and b[1] == 0xF8:      # cmp eax, imm8
            thresh = b[2]
            p = 3
        elif b[0] == 0x3D:                      # cmp eax, imm32
            thresh = struct.unpack_from('<I', b, 1)[0]
            p = 5
        else:
            raise ValueError(f'bad case @{addr:x}: {b[:8].hex()}')
        if b[p] == 0x0F and b[p + 1] == 0x8C:   # jl rel32
            nxt = addr + p + 6 + struct.unpack_from('<i', b, p + 2)[0]
            p += 6
        elif b[p] == 0x7C:                       # jl rel8
            nxt = addr + p + 2 + struct.unpack_from('<b', b, p + 1)[0]
            p += 2
        else:
            raise ValueError(f'no jl @{addr:x}+{p}')
        assert b[p] == 0xB9
        base = struct.unpack_from('<I', b, p + 1)[0]
        segs.append((thresh, base))
        addr = nxt


lens = struct.unpack_from('<50I', data, off(0x421160))
bases = struct.unpack_from('<50H', data, off(0x4210F8))
caseidx = data[off(0x40DEBC):off(0x40DEBC) + 43]
jumptab = struct.unpack_from('<25I', data, off(0x40DE58))  # 24 cases + default
chains = [parse_chain(a) for a in jumptab]


def expected_chain(base, n):
    """Row-end crossings of [base, base+n): [(T, next_row_base), ...]."""
    segs = []
    t = 0
    jis = base
    while t < n:
        room = 0x7E - (jis & 0xFF) + 1
        if t + room >= n:
            break
        t += room
        jis = ((jis >> 8) + 1) << 8 | 0x21
        segs.append((t, jis))
    return segs


# group -> chain: caseidx[g-1] (the `dec edi` at 0x40dba6); groups with no
# case (g=0 or g-1>0x2a) get []. Verified against expected crossings below.
group_chain = {0: [], 44: [], 45: [], 46: [], 47: [], 48: [], 49: []}
for g in range(1, 44):
    group_chain[g] = chains[caseidx[g - 1]]

mismatches = 0
for g in range(50):
    exp = expected_chain(bases[g], lens[g])
    got = group_chain[g]
    # the case chain may cover more crossings than the group needs if the
    # group is short; every expected crossing must be present in order
    if exp != got[:len(exp)] and exp != got:
        print(f'g{g}: expected {exp} got {got}')
        mismatches += 1


def db60(flat):
    total = sum(lens)
    idx = flat
    if idx > total:
        idx -= total
    elif idx < 0:
        idx += total
    g = 0
    while g < 50 and idx >= lens[g]:
        idx -= lens[g]
        g += 1
    if g >= 50:
        return 0
    jis = bases[g] + idx
    for t, b in group_chain[g]:
        if idx >= t:
            jis = b + (idx - t)
            break
    return jis2cp932(jis)


if __name__ == '__main__':
    total = sum(lens)
    print(f'chain mismatches (order-insensitive): {mismatches}')
    # chains are stored descending (largest threshold first); compare sets
    for g in range(50):
        exp = sorted(expected_chain(bases[g], lens[g]))
        got = sorted(group_chain[g])
        if exp != got:
            print(f'  g{g}: expected {exp} got {got}')

    # the engine's codes are NOT real JIS: rows overflow (0x3177+8=0x317F
    # -> 押). Validate the actual contract: every entry is a valid CP932
    # double-byte code and all 2965 are unique (the full L1 kanji set).
    got = [db60(i) for i in range(total)]
    bad = [i for i, c in enumerate(got)
           if not (0x81 <= (c >> 8) <= 0x9F or 0xE0 <= (c >> 8) <= 0xEF)
           or not (0x40 <= (c & 0xFF) <= 0xFC and (c & 0xFF) != 0x7F)]
    uniq = len(set(got))
    print(f'total={total} invalid_cp932={len(bad)} unique={uniq}')
    if bad:
        print(' first bad:', bad[:5], [hex(got[i]) for i in bad[:5]])
    txt = ''.join(struct.pack('>H', c).decode('cp932') for c in got)
    print('first 32:', txt[:32])
    print('last 16 :', txt[-16:])
    # per-group preview
    flat = 0
    for g in range(50):
        s = txt[flat:flat + lens[g]]
        print(f'g{g:2d} len={lens[g]:4d} {s[:10]}')
        flat += lens[g]


def export_header(path=None):
    """Write the extracted dictionary + keyboard tables as a C++ header."""
    if path is None:
        path = DEFAULT_HEADER
    total = sum(lens)
    chars = [db60(i) for i in range(total)]
    offs, acc = [], 0
    for n in lens:
        offs.append(acc)
        acc += n
    offs.append(acc)

    def kb_table(base, n, blank0, blank_tail):
        t = []
        for i in range(n):
            if (blank0 and i == 0) or i >= blank_tail:
                t.append(0)
                continue
            c = jis2cp932(base + i)
            try:
                struct.pack('>H', c).decode('cp932')
            except UnicodeDecodeError:
                c = 0
            t.append(c)
        return t

    hira = kb_table(0x2420, 96, True, 84)
    kata = kb_table(0x2520, 96, True, 84)
    alnum = kb_table(0x2330, 80, False, 999)

    def fmt(vals, per=12):
        out = []
        for i in range(0, len(vals), per):
            out.append('    ' + ','.join(f'0x{v:04x}' for v in vals[i:i + per]) + ',')
        return '\n'.join(out)

    with open(path, 'w') as f:
        f.write('''// Generated by tools/name_dict_extract.py from Fgos.exe — DO NOT EDIT.
//
// The name-entry kanji dictionary (0x40db60/0x40dae0): all 2965 JIS X 0208
// level-1 kanji in the engine's compact "row-overflow" encoding, converted
// to CP932, partitioned into 50 groups by reading initial (gojuon order of
// the 50-sound picker; cell (row, col) -> group row + 5*(9-col)). The
// candidate page = CHARS[(group_base + scroll) .. +96).
// Keyboard tables: hiragana JIS 0x2420+i (entry 0 and 84+ blank, builder
// 0x40d910), katakana 0x2520+i (0x40d990), full-width alnum 0x2330+i
// (0x40da10, 80 entries). Zero = blank cell.
#pragma once
#include <cstdint>
namespace nd {
inline constexpr int GROUPS = 50;
inline constexpr int TOTAL = 2965;
inline constexpr uint16_t GROUP_OFF[GROUPS + 1] = {
%s
};
inline constexpr uint16_t CHARS[TOTAL] = {
%s
};
inline constexpr uint16_t HIRA[96] = {
%s
};
inline constexpr uint16_t KATA[96] = {
%s
};
inline constexpr uint16_t ALNUM[80] = {
%s
};
}  // namespace nd
''' % (fmt(offs), fmt(chars), fmt(hira), fmt(kata), fmt(alnum)))
    print(f'wrote {path}: {total} chars, groups off len {len(offs)}')


if __name__ == '__main__' and '--export' in sys.argv:
    i = sys.argv.index('--export')
    export_header(sys.argv[i + 1] if i + 1 < len(sys.argv) else None)
