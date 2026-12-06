#!/bin/bash
# Prueba de regresión en la PC: compila el arnés, juega el comienzo con el disco japonés y con el parcheado, y falla
# si el juego se cuelga, si aparecen accesos nulos nuevos o si no llega a la ciudad. Uso: tools/regresion.sh
set -e
cd "$(dirname "$0")/.."
make -f Makefile.host -j2 > /dev/null
JP=${DW_JP:-discos/dw1_jp.bin}   # imagen japonesa 1.0 (no se incluye)
ES=${DW_ES:-discos/dw1_es.bin}   # la misma, con el parche al español (no se incluye)
P="start@200,o@400,o@700,o@1000,o@1300"
for f in $(seq 1500 100 2600); do P="$P,o@$f"; done
P="$P,start@2700,o@2800,o@2900,start@3000,o@3100"
for f in $(seq 3200 60 9000); do P="$P,o@$f"; done
fail=0
for disc in "$JP" "$ES"; do
    d=$(mktemp -d)
    (cd "$d" && timeout 900 "$OLDPWD/dw1_host" "$disc" 9000 1500 "$P" > log.txt 2>&1) || true
    if ! grep -q "^fin: 9000" "$d/log.txt"; then echo "FALLA: $(basename "$disc") no terminó"; tail -5 "$d/log.txt"; fail=1; fi
    if grep -q "^NULO\|^CUELGUE" "$d/log.txt"; then echo "FALLA: $(basename "$disc") accesos nulos:"; grep "^NULO\|^CUELGUE" "$d/log.txt"; fail=1; fi
    echo "$(basename "$disc"): $(ls "$d/capturas" | wc -l) capturas en $d/capturas"
done
[ $fail = 0 ] && echo "regresión: bien"
exit $fail
