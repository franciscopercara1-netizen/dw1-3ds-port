#!/usr/bin/env python3
"""Saca archivos de la raíz de una imagen de disco de PS1 (.bin de 2352 bytes por sector o .iso de 2048).
uso: iso_extract.py IMAGEN CARPETA_DESTINO [NOMBRE...]   (sin nombres: todos los de la raíz)"""
import os, struct, sys

img, out = sys.argv[1], sys.argv[2]
want = set(sys.argv[3:])
f = open(img, 'rb')
size = os.path.getsize(img)
f.seek(0)
raw = size % 2352 == 0 and f.read(12) == b'\x00' + b'\xff' * 10 + b'\x00'

def sector(lba):
    f.seek(lba * 2352 + 24 if raw else lba * 2048)
    return f.read(2048)

pvd = sector(16)
root_lba, root_size = struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0]
os.makedirs(out, exist_ok=True)
d = b''.join(sector(root_lba + i) for i in range((root_size + 2047) // 2048))
o = 0
while o < len(d):
    ln = d[o]
    if ln == 0:
        o = (o // 2048 + 1) * 2048
        continue
    lba, sz, flags, nl = struct.unpack_from('<I', d, o + 2)[0], struct.unpack_from('<I', d, o + 10)[0], d[o + 25], d[o + 32]
    name = d[o + 33:o + 33 + nl].decode('ascii', 'replace').split(';')[0]
    if not flags & 2 and name not in ('\x00', '\x01') and (not want or name in want):
        data = b''.join(sector(lba + i) for i in range((sz + 2047) // 2048))[:sz]
        open(os.path.join(out, name), 'wb').write(data)
    o += ln
