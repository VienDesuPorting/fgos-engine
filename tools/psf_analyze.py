#!/usr/bin/env python3
"""FGOS script analyzer: builds a flow map of Sadistic Medicine .psf scripts.

Usage: psf_analyze.py <script_dir> <out_dir>

Outputs (in out_dir):
  - flow_map.txt  — per-file structure summary (labels, choices, jumps),
                    global cross-file jump graph (JF), choice list with
                    options, variable statistics, CG (GL) usage per scene
  - choices.json  — all CS choices as JSON
"""
import glob
import json
import os
import re
import sys
import collections

if len(sys.argv) != 3:
    sys.exit(__doc__)
SRC = sys.argv[1]
OUT = sys.argv[2]
if not os.path.isdir(SRC):
    sys.exit(f'{SRC}: нет такого каталога')
os.makedirs(OUT, exist_ok=True)

def decode(path):
    raw = open(path, 'rb').read()
    return bytes(b ^ 0xFF for b in raw).decode('cp932', 'replace')

files = {}
for path in sorted(glob.glob(os.path.join(SRC, '*.psf'))):
    name = os.path.basename(path)[:-4].lower()
    files[name] = decode(path).splitlines()
if not files:
    sys.exit(f'нет .psf в каталоге {SRC}')

# ---- global structures ----
jump_graph = collections.defaultdict(set)   # from -> set(to)
choices = []                                 # (file, question, options)
labels = collections.defaultdict(list)       # file -> labels
vars_used = collections.Counter()
cg_usage = collections.defaultdict(list)     # cg number -> files
stats = {'files': len(files), 'text_lines': 0, 'commands': collections.Counter()}

CMD = re.compile(r'^([A-Z#][A-Z0-9_]{0,11})\b')
LABEL = re.compile(r'^:([A-Za-z0-9_]+)')
JF = re.compile(r'^JF\s+(\S+)', re.I)
JP = re.compile(r'^JP\s+:?(\S+)', re.I)
IF_ = re.compile(r'^IF\s+(.+?)\s+:([A-Za-z0-9_]+)', re.I)
VAR = re.compile(r'\$([A-Za-z0-9_]+)')
GL = re.compile(r'^GL\s+(\d+)', re.I)
CS_OPT = re.compile(r'《([^》]*)》')

for fname, lines in files.items():
    for ln in lines:
        s = ln.strip()
        if not s or s.startswith('/'):
            continue
        if s.startswith(':'):
            m = LABEL.match(s)
            if m: labels[fname].append(m.group(1))
            continue
        # SJIS-led line = narrative text
        try:
            first = ln[0]
        except IndexError:
            continue
        if ord(first) > 0x80 or s.startswith('&'):
            stats['text_lines'] += 1
            continue
        m = CMD.match(s)
        cmd = m.group(1).upper() if m else '?'
        stats['commands'][cmd] += 1
        if cmd == 'JF':
            mm = JF.match(s)
            if mm: jump_graph[fname].add(mm.group(1).lower())
        elif cmd == 'JP':
            pass  # internal
        elif cmd == 'IF':
            mm = IF_.match(s)
            if mm: jump_graph[fname].add(f'{fname}#{mm.group(2).lower()}')
            for v in VAR.findall(s): vars_used[v] += 1
        elif cmd == 'CS':
            opts = CS_OPT.findall(s)
            q = re.sub(r'《[^》]*》', '', s[2:]).strip()
            choices.append({'file': fname, 'question': q, 'options': opts})
        elif cmd == 'GL':
            mm = GL.match(s)
            if mm: cg_usage[int(mm.group(1))].append(fname)
        elif cmd.startswith('$'):
            for v in VAR.findall(s): vars_used[v] += 1
        elif cmd == 'MVP':
            jump_graph[fname].add(f'@movie:{s[3:].strip().lower()}')

# ---- write outputs ----
with open(os.path.join(OUT, 'flow_map.txt'), 'w', encoding='utf-8') as f:
    f.write('FGOS SCRIPT FLOW MAP — Sadistic Medicine\n')
    f.write('=' * 60 + '\n\n')
    f.write(f"files: {stats['files']}, narrative text lines: {stats['text_lines']}\n")
    f.write('command usage: ' + ', '.join(f'{c}:{n}' for c, n in stats['commands'].most_common()) + '\n\n')

    f.write('--- CROSS-FILE JUMPS (JF / IF) ---\n')
    for src in sorted(jump_graph):
        dsts = ', '.join(sorted(jump_graph[src]))
        f.write(f'{src:12} -> {dsts}\n')

    f.write('\n--- LABELS PER FILE ---\n')
    for fname in sorted(labels):
        if labels[fname]:
            f.write(f'{fname:12}: {", ".join(labels[fname])}\n')

    f.write('\n--- CHOICES (CS) ---\n')
    for i, c in enumerate(choices, 1):
        f.write(f'[{i:03d}] {c["file"]}: {c["question"]}\n')
        for j, o in enumerate(c['options'], 1):
            f.write(f'      {j}) {o}\n')

    f.write('\n--- VARIABLES ---\n')
    for v, n in vars_used.most_common():
        f.write(f'${v}: {n}\n')

    f.write('\n--- CG USAGE (GL number -> files) ---\n')
    for cg in sorted(cg_usage):
        f.write(f'CG {cg:3d}: {", ".join(sorted(set(cg_usage[cg])))}\n')

with open(os.path.join(OUT, 'choices.json'), 'w', encoding='utf-8') as f:
    json.dump(choices, f, ensure_ascii=False, indent=1)

print('files:', stats['files'])
print('text lines:', stats['text_lines'])
print('choices:', len(choices))
print('vars:', dict(vars_used.most_common(15)))
print('-> ', os.path.join(OUT, 'flow_map.txt'))
