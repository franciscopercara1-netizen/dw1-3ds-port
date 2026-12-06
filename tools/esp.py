#!/usr/bin/env python3
"""El parche al español (DW-Esp, sobre el disco japonés): lo que cambia en el ejecutable y en los overlays, como
registros que el port aplica al arrancar (shim/psyq/esp.c) si el disco es el parcheado.

El parche cambia tres clases de cosas:
  - archivos que se leen del disco (guiones, mapas, texturas): nada que hacer, el port lee el mismo disco;
  - datos de SLPS_017.97 y de los *_REL.BIN (textos, tablas, la letra, punteros a textos que movió): los registros
    de acá. Los bytes se leen al arrancar de los archivos del propio disco (el port no lleva texto traducido);
  - algunas instrucciones (anchos, posiciones, direcciones de textos): arreglos en C en tools_patch_src.py (ESP),
    que dependen de port_esp.

Dónde va cada byte en el port: las variables con dirección PS1 conocida están en grupos que respetan las distancias
de la PS1 (tools/layout_ld.py, ld/clusters.json), así que una dirección PS1 dentro de un grupo es
"inicio del grupo + (dirección - base)". Fuera de los grupos se busca el símbolo del decomp que la contiene (si en
el port es global). Lo que no tiene lugar se informa y se salta.

Registros: bytes cambiados (tramos de bytes distintos) y punteros (una palabra alineada que en las dos versiones es
una dirección PS1): el destino del puntero se resuelve igual, al enlazar.
Necesita los archivos originales (disks/jp del decomp) y los parcheados (tools/iso_extract.py del disco parcheado).
Escribe gen/esp_records.c."""
import os
import glob, json, re, struct, subprocess, sys

DECOMP = os.environ.get('DW_DECOMP', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'dw_decomp'))
ORIG = DECOMP + '/disks/jp/'
PATCHED = sys.argv[1] if len(sys.argv) > 1 else os.environ.get('DW_PATCHED', 'patched/')
CFG = DECOMP + '/config/jp/'
NM = '/opt/devkitpro/devkitARM/bin/arm-none-eabi-nm'
OVLS = ['btl', 'std', 'fish', 'evl', 'kar', 'vs', 'mov', 'doo2', 'dooa', 'trn', 'shop', 'dget', 'trn2', 'murd', 'endi', 'eab']
UNITS = ['main'] + OVLS

clusters = json.load(open('ld/clusters.json'))
# between the end of the code and the first game variable: PsyQ's own data, unused by the port's libraries
GAP_LO = 0x80119F14
GAP_HI = min(c['base'] for c in clusters if c['unit'] == 'main')

# PS1 symbols per unit: (address, size, name)
ps1 = {u: [] for u in UNITS}
for f in glob.glob(CFG + 'symbols*.txt'):
    m = re.match(r'.*symbols_?(\w*)\.txt', f)
    unit = m.group(1) if m.group(1) in OVLS else 'main'
    for l in open(f):
        r = re.match(r'\s*(\w+)\s*=\s*(0x[0-9A-Fa-f]+);(?:.*size:(0x[0-9A-Fa-f]+))?', l)
        if r:
            ps1[unit].append((int(r.group(2), 16), int(r.group(3), 16) if r.group(3) else 0, r.group(1)))
for u in UNITS:
    ps1[u].sort()

# what is global in the port (names defined in the game objects)
native = set()
for l in subprocess.run([NM, '--defined-only', '-g'] + glob.glob('build/3ds/game/src/**/*.o', recursive=True),
                        capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3:
        native.add(p[2])


def place_lim(unit, addr):
    """(C expression of the native address of a PS1 address, the PS1 address where that place ends) or (None, 0)"""
    for c in clusters:
        if c['unit'] == unit and c['base'] <= addr < c['end']:
            return f"{c['label']}_start + {addr - c['base']:#x}", c['end']
    syms = ps1[unit] + (ps1['main'] if unit != 'main' else [])
    best = None
    for i, (a, sz, name) in enumerate(syms):
        if a > addr:
            break
        end = a + sz if sz else (syms[i + 1][0] if i + 1 < len(syms) else a + 4)
        if addr < end:
            best = (a, name, end)
    if best and best[1] in native:
        return f"(char *)&{best[1]} + {addr - best[0]:#x}", best[2]
    if unit == 'main' and GAP_LO <= addr < GAP_HI:   # PsyQ's data (the patch keeps new texts there)
        return f"port_ps1_gap + {addr - GAP_LO:#x}", GAP_HI
    return None, 0


def place(unit, addr):
    return place_lim(unit, addr)[0]


def text_ranges(unit):
    """The code's file ranges (the c/asm subsegments) and the file's load address."""
    if unit == 'main':
        return 0x80090000, [(0x800, 0x89F14)]
    y = open(CFG + unit + '.yaml').read()
    segs = re.findall(r'start: (0x[0-9A-F]+)\n\s+vram: (0x[0-9A-F]+)', y)
    vram0 = int(segs[0][1], 16) - int(segs[0][0], 16)
    subs = [(int(o, 16), t) for o, t in re.findall(r'- \[(0x[0-9A-F]+), ([.\w]+)', y)]
    return vram0, [(o, subs[i + 1][0]) for i, (o, t) in enumerate(subs) if t in ('c', 'asm') and i + 1 < len(subs)]


def isptr(v):
    return 0x80010000 <= v < 0x80200000


# a word is a pointer only where the port's variable holds a pointer too (the object has a relocation there): the
# letter's pixels, for example, can look like PS1 addresses
OBJDUMP = '/opt/devkitpro/devkitARM/bin/arm-none-eabi-objdump'
relocs = {}
def native_ptr(unit, addr):
    for c in clusters:
        if c['unit'] != unit or not (c['base'] <= addr < c['end']):
            continue
        for a, size, name, obj, sec in c['vars']:
            if a <= addr < a + size:
                if obj not in relocs:
                    relocs[obj] = set()
                    cur = None
                    for l in subprocess.run([OBJDUMP, '-r', obj], capture_output=True, text=True).stdout.splitlines():
                        m = re.match(r'RELOCATION RECORDS FOR \[(\S+)\]', l)
                        if m:
                            cur = m.group(1)
                        m = re.match(r'^([0-9a-f]{8}) R_ARM_ABS32', l)
                        if m and cur:
                            relocs[obj].add((cur, int(m.group(1), 16)))
                return (sec, addr - a) in relocs[obj]
        return False
    return True   # outside the game's variables (PsyQ's area): trust the values


recs, skipped, externs = [], 0, set()
skip_at = []
files = ['SLPS_017.97'] + [u.upper() + '_REL.BIN' for u in OVLS]
for fi, fname in enumerate(files):
    unit = UNITS[fi]
    try:
        a = open(ORIG + fname, 'rb').read()
        b = open(PATCHED + fname, 'rb').read()
    except FileNotFoundError:
        continue
    assert len(a) == len(b), fname
    vram0, text = text_ranges(unit)
    intext = lambda o: any(s <= o < e for s, e in text)
    done = set()
    for o in range(0, len(a) - 3, 4):   # pointer words first
        if intext(o):
            continue
        wa, wb = struct.unpack_from('<I', a, o)[0], struct.unpack_from('<I', b, o)[0]
        if wa != wb and isptr(wa) and isptr(wb) and native_ptr(unit, vram0 + o):
            dst, tgt = place(unit, vram0 + o), place(unit, wb)
            if dst and tgt:
                recs.append((fi, o, 4, 1, dst, tgt, wa))
            else:
                skipped += 4
                if '-v' in sys.argv: print('puntero sin lugar', unit, hex(vram0 + o), hex(wa), '->', hex(wb), dst, tgt)
            done.update(range(o, o + 4))
    o = 0
    while o < len(a):   # then runs of changed bytes, cut where the place changes
        if a[o] != b[o] and o not in done and not intext(o):
            e = o
            while e < len(a) and a[e] != b[e] and e not in done and not intext(e):
                e += 1
            if unit == 'main':   # the overlays' data that lives in the executable's file (vs_intro's texts...)
                for oc in clusters:
                    if oc['unit'] == 'main':
                        continue
                    for va, vsz, vname, vobj, vsec in oc['vars']:
                        lo, hi = max(vram0 + o, va, oc['base']), min(vram0 + e, va + max(vsz, 1), oc['end'])
                        if lo < hi:
                            recs.append((fi, lo - vram0, hi - lo, 0, f"{oc['label']}_start + {lo - oc['base']:#x}", None, 0))
            while o < e:
                dst, lim = place_lim(unit, vram0 + o)
                n = 1
                if dst:   # as far as the run and the place go
                    n = min(e, lim - vram0) - o
                    recs.append((fi, o, n, 0, dst, None, 0))
                else:
                    skipped += 1
                    skip_at.append((unit, vram0 + o))
                o += n
        else:
            o += 1

externs.add('port_ps1_gap')
for r in recs:
    for expr in (r[4], r[5]):
        if expr:
            m = re.match(r'(\w+_start) \+', expr) or re.match(r'\(char \*\)&(\w+) \+', expr) or re.match(r'(port_ps1_gap) \+', expr)
            externs.add(m.group(1))

c = '/* generado por tools/esp.py: lo que el parche al español cambia en el ejecutable y los overlays.\n'
c += ' * Solo posiciones: los bytes se leen del disco al arrancar (shim/psyq/esp.c). */\n#include <stdint.h>\n'
c += 'PLACEHOLDER_EXTERNS'
c += f'char port_ps1_gap[{GAP_HI - GAP_LO:#x}];\n'
c += '/* la memoria del programa principal de la PS1 -> el port (para port_ps1) */\n'
c += 'typedef struct { uint32_t base, end; char *start; } PortPs1Range;\nconst PortPs1Range port_ps1_ranges[] = {\n'
for cl in clusters:
    if cl['unit'] == 'main':
        externs.add(cl['label'] + '_start')
        c += f"\t{{{cl['base']:#x}, {cl['end']:#x}, {cl['label']}_start}},\n"
c += f'\t{{{GAP_LO:#x}, {GAP_HI:#x}, port_ps1_gap}},\n}};\nconst int port_ps1_range_count = {sum(1 for cl in clusters if cl["unit"] == "main") + 1};\n'
c += 'const char *const port_esp_files[] = {' + ', '.join(f'"\\\\{f};1"' for f in files) + '};\n'
c += 'typedef struct { char *dst; char *target; uint32_t off, orig; uint16_t len; uint8_t file, ptr; } PortEspRecord;\n'
c += 'const PortEspRecord port_esp_records[] = {\n'
for fi, off, ln, ptr, dst, tgt, orig in recs:
    c += f'\t{{{dst}, {tgt or 0}, {off:#x}, {orig:#x}, {ln}, {fi}, {ptr}}},\n'
c += '};\nconst int port_esp_record_count = %d;\n' % len(recs)
c = c.replace('PLACEHOLDER_EXTERNS', ''.join(f'extern char {e}[];\n' for e in sorted(externs - {'port_ps1_gap'})))
open('gen/esp_records.c', 'w').write(c)
print(len(recs), 'registros,', sum(r[2] for r in recs if not r[3]), 'bytes,', sum(r[3] for r in recs), 'punteros; sin lugar:', skipped, 'bytes')

if '-v' in sys.argv:
    runs = []
    for u, a in skip_at:
        if runs and runs[-1][0] == u and a - runs[-1][2] <= 8:
            runs[-1][2] = a + 1
        else:
            runs.append([u, a, a + 1])
    for u, a, e in runs:
        near = [x for x in ps1[u] + ps1['main'] if x[0] <= a]
        near = max(near) if near else None
        print(u, hex(a), e - a, near and (near[2], hex(near[0]), near[2] in native))
