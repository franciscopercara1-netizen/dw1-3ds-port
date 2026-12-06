#!/bin/sh
# Baja la decompilación de Digimon World (jype0/dw_decomp) al lado de este repositorio, en la versión con la que se
# probó el port (../dw_decomp). Después: python3 tools_patch_src.py && make
set -e
cd "$(dirname "$0")/../.."
[ -d dw_decomp ] || git clone https://github.com/jype0/dw_decomp.git dw_decomp
cd dw_decomp && git fetch -q origin && git checkout -q aaf69a4491cbf275ffd24df19fe78010151c10f2
echo "dw_decomp listo en $(pwd) (commit aaf69a4)"
