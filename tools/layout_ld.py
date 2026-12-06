#!/usr/bin/env python3
"""PS1 memory layout for the game's globals.

The PS1 game sometimes depends on what lies next to a variable in RAM (a string without its final 0 followed by a
zero variable, a loop that writes past a 1-element array into the next one, a file read into a buffer that spills into
the following variable). So every game global whose PS1 address is known (dw_decomp config/jp/symbols*.txt) is placed
at the same distance from its neighbours as on the PS1: per unit (main, btl, std, ...), in clusters of nearby
addresses, each variable at cluster_start + (PS1 address - cluster's first PS1 address). Read-only tables stay in
.rodata. Overlay clusters are listed in gen/ovl_table.c, so the runtime can put their initial values back when the game
loads that overlay again.

Needs the 3DS objects (build/game) for the symbol -> section map. Writes ld/3dsx.ld, ld/ovl_host.ld, gen/ovl_table.c."""
import re, glob, subprocess, os, sys, collections

CFG = os.path.join(os.environ.get('DW_DECOMP', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'dw_decomp')), 'config', 'jp')
if not os.path.isdir(CFG): sys.exit('no encuentro la decompilación: ' + CFG + ' (DECOMP=... o DW_DECOMP=...)')
MODE = sys.argv[1] if len(sys.argv) > 1 else '3ds'   # 3ds | host (PC harness) | arm (harness for ARM Linux, qemu)
HOST = MODE != '3ds'
OBJDUMP = {'host': 'objdump', 'arm': 'arm-linux-gnueabihf-objdump'}.get(MODE) or '/opt/devkitpro/devkitARM/bin/arm-none-eabi-objdump'
OBJCOPY = {'host': 'objcopy', 'arm': 'arm-linux-gnueabihf-objcopy'}.get(MODE) or '/opt/devkitpro/devkitARM/bin/arm-none-eabi-objcopy'
OBJDIR = f'build/{MODE}/game'
OVLS = ['btl', 'std', 'fish', 'evl', 'kar', 'vs', 'mov', 'doo2', 'dooa', 'trn', 'shop', 'dget', 'trn2', 'murd', 'endi', 'eab']  # Overlay enum order (BTL_REL = 1)
UNITS = ['main'] + OVLS
GAP = 0x10000  # a larger hole between two PS1 addresses starts a new cluster

ps1 = {}
for f in glob.glob(CFG + '/symbols*.txt'):
    for l in open(f):
        r = re.match(r'\s*(\w+)\s*=\s*(0x[0-9A-Fa-f]+)', l)
        if r:
            ps1[r.group(1)] = int(r.group(2), 16)

# native: unit -> [(ps1 address, name, object path relative to src/, section, size)]
syms = collections.defaultdict(list)
align = {}   # (object, section) -> alignment
for o in sorted(glob.glob(OBJDIR + '/src/**/*.o', recursive=True)):
    rel = o.split('/game/')[1]                      # src/main/efe.o
    unit = rel.split('/')[1]
    for l in subprocess.run([OBJDUMP, '-h', o], capture_output=True, text=True).stdout.splitlines():
        m = re.match(r'^\s*\d+ (\S+)\s+[0-9a-f]+\s+[0-9a-f]+\s+[0-9a-f]+\s+[0-9a-f]+\s+2\*\*(\d+)', l)
        if m:
            align[(o, m.group(1))] = 1 << int(m.group(2))
    for l in subprocess.run([OBJDUMP, '-t', o], capture_output=True, text=True).stdout.splitlines():
        p = l.split()
        if len(p) >= 6 and p[-4] == 'O' if len(p) >= 6 else False:
            pass
        m = re.match(r'^[0-9a-f]{8} ([lg])\s+O (\S+)\s+([0-9a-f]{8}) (\S+)$', l)
        if not m:
            continue
        sec, size, name = m.group(2), int(m.group(3), 16), m.group(4)
        if name not in ps1 or not (sec.startswith('.data.') or sec.startswith('.bss.')):
            continue
        syms[unit].append((ps1[name], name, rel, sec, size, o))

rules = ''
table = []
clusters_json = []
realign = collections.defaultdict(list)
for u in UNITS:
    lst = sorted(syms.get(u, []))
    # a variable bigger here than on the PS1 (a jmp_buf: the ARM one keeps more registers) cannot keep its place:
    # it goes with the unit's variables without a PS1 address, and a warning says so
    while True:
        bad = [i for i in range(len(lst) - 1) if lst[i][0] + lst[i][4] > lst[i + 1][0]]
        if not bad:
            break
        print(f'aviso: {u}: {lst[bad[0]][1]} ocupa más que en la PS1, va fuera del orden PS1')
        del lst[bad[0]]
    clusters = []
    for s in lst:
        if clusters and s[0] - (clusters[-1][-1][0] + clusters[-1][-1][4]) <= GAP:
            clusters[-1].append(s)
        else:
            clusters.append([s])
    for k, c in enumerate(clusters):
        base = c[0][0] & ~63
        lab = f'__dw_{u}_{k}'
        rules += f'\t\t. = ALIGN(64);\n\t\t{lab}_start = .;\n'
        prev_end = base; prev_name = '-'
        for a, name, rel, sec, size, obj in c:
            if a < prev_end:
                raise SystemExit(f'{u}: {name} at {a:#x} overlaps the previous variable {prev_name} (ends {prev_end:#x})')
            rules += f'\t\t. = {lab}_start + {a - base:#x}; KEEP(*{rel}({sec}))\n'
            prev_end = a + size; prev_name = name
            # GCC aligns arrays more than the PS1 compiler did (4 on ARM, up to 32 on x86): lower the section's
            # alignment to what the PS1 address has, or the linker would move the variable
            al = align.get((obj, sec), 1)
            if (a - base) % al:
                need = al
                while (a - base) % need:
                    need //= 2
                realign[obj].append(f'--set-section-alignment={sec}={need}')
        if k == len(clusters) - 1:   # the unit's variables with no PS1 address
            rules += f'\t\t*/src/{u}/*.o(.data .data.* .bss .bss.*)\n'
        rules += f'\t\t{lab}_end = .;\n'
        table.append((u, lab))
        clusters_json.append({'unit': u, 'label': lab, 'base': base, 'end': prev_end,
                              'vars': [[a, size, name, obj, sec] for a, name, rel, sec, size, obj in c]})
    if not clusters:
        rules += f'\t\t*/src/{u}/*.o(.data .data.* .bss .bss.*)\n'

for obj, args in realign.items():
    subprocess.run([OBJCOPY] + args + [obj], check=True)
if realign:
    print('alineación bajada en', sum(len(v) for v in realign.values()), 'variables')

# 3DS: a copy of 3dsx.ld with the layout first in .data (before the generic .data/.bss rules can take the sections)
if not HOST:
    src = open('/opt/devkitpro/devkitARM/arm-none-eabi/lib/3dsx.ld').read()
    src = src.replace('\t.data :\n\t{\n\t\t*(.data)\n', '\t.data :\n\t{\n' + rules + '\t\t*(.data)\n', 1)
    assert src.count('__dw_main_0_start = .') == 1
    open('ld/3dsx.ld', 'w').write(src)
else:   # host: an output section placed before .data in the default script, so its rules are matched first
    open(f'ld/ovl_{MODE}.ld', 'w').write('SECTIONS {\n\t.dw_data : {\n' + rules + '\t}\n} INSERT BEFORE .data;\n')

import json
json.dump(clusters_json, open(f'ld/clusters_{MODE}.json' if HOST else 'ld/clusters.json', 'w'), indent=0)

# runtime table: each overlay's clusters (snapshotted at boot, put back when the game loads the overlay)
c = '/* generated by tools_layout_ld.py */\n#include <stddef.h>\n'
for u, lab in table:
    c += f'extern char {lab}_start[], {lab}_end[];\n'
c += 'typedef struct { int ovl; char *start, *end; } PortOverlayRange;\nconst PortOverlayRange port_overlay_ranges[] = {\n'
n = 0
for u, lab in table:
    if u != 'main':
        c += f'\t{{{OVLS.index(u) + 1}, {lab}_start, {lab}_end}},  /* {u} */\n'
        n += 1
c += '};\nconst int port_overlay_range_count = %d;\n' % n
open(f'gen/ovl_table_{MODE}.c' if HOST else 'gen/ovl_table.c', 'w').write(c)
print('placed', sum(len(v) for v in syms.values()), 'variables in', len(table), 'clusters')
