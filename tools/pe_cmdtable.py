#!/usr/bin/env python3
"""Search Fgos.exe for the script command dispatch table:
short uppercase command names (TL, TP, ...) as null-terminated strings,
and dump the region around them.

Usage: pe_cmdtable.py <Fgos.exe>

Requires the 'pefile' package (pip install pefile).
"""
import re
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    import pefile
    pe = pefile.PE(sys.argv[1])
    base = pe.OPTIONAL_HEADER.ImageBase

    # Gather all null-terminated 1-8 char uppercase-ish tokens per section
    for sec in pe.sections:
        name = sec.Name.rstrip(b'\x00').decode('ascii', 'replace')
        if name not in ('.rdata', '.data', '.text'):
            continue
        buf = sec.get_data()
        sbase = base + sec.VirtualAddress
        print(f'===== {name} =====')
        i = 0
        hits = []
        while i < len(buf):
            # find candidate: [A-Z][A-Z0-9_]{0,9}\0
            m = re.match(rb'[A-Z][A-Z0-9_]{0,9}\x00', buf[i:])
            if m:
                tok = m.group(0)[:-1].decode()
                hits.append((sbase + i, tok))
                i += len(m.group(0))
            else:
                i += 1
        for addr, tok in hits:
            print(f'{addr:#010x}  {tok}')


if __name__ == '__main__':
    main()
