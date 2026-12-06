# Digimon World (PS1) para Nintendo 3DS

Port nativo de **Digimon World** (PlayStation, versión japonesa 1.0) para **Nintendo 3DS**, pensado para la
**Old 3DS**, con la pantalla de abajo al estilo de *Digimon World Re:Digitize Decode*: mapa del área que gira con
la cámara, menús táctiles o con botones, menú de combate abajo. Se juega con la retraducción al español aplicada.

> Proyecto hecho 100 % con IA a partir de la decompilación de la comunidad. No probado todavía en una consola real
> (sí en el emulador Azahar, a unos 20 FPS, como la PS1 original).

**Este repositorio no incluye nada del juego.** El port lee todo (gráficos, sonido, textos, guiones) de la imagen
del disco de cada uno al arrancar. Para jugarlo hace falta una copia original propia.

## Para jugar (sin compilar)

Usá el **kit armador** (en *Releases*): con tu imagen japonesa 1.0 y el parche oficial de la traducción arma la
carpeta para la SD con el `.3dsx`, el `.cia` y el juego en español. Ver el `LEEME.txt` del kit.

En la SD:

| Archivo | Qué es |
|---|---|
| `sd:/3ds/dw1/dw1.bin` | tu imagen del juego (japonesa 1.0 con el parche al español; `.bin` o `.iso`) |
| `sd:/3ds/dw1_decode_17.3dsx` | el port, para el Homebrew Launcher |
| `sd:/cias/dw1_decode_17.cia` | el port instalable con FBI |
| `sd:/3ds/dw1/tarjeta1.mcd` | la tarjeta de memoria (se crea sola) |
| `sd:/3ds/dspfirm.cdc` | el programa de sonido de la 3DS (se saca solo de la consola la primera vez) |

## Compilar

Requisitos: Linux, [devkitPro](https://devkitpro.org) (devkitARM + libctru + citro3d), Python 3, y la
decompilación [jype0/dw_decomp](https://github.com/jype0/dw_decomp) en `../dw_decomp` (probado con el commit
`aaf69a4`). Para el `.cia`, además `makerom` (Project_CTR) y `bannertool`.

```sh
tools/obtener_decomp.sh           # baja la decompilación en ../dw_decomp (commit aaf69a4)
python3 tools_patch_src.py        # arma gamesrc/ desde la decompilación con los arreglos del port
make                              # dw1.3dsx (3DS)
make cia                          # dw1.cia  (MAKEROM=... BANNERTOOL=... si no están en el PATH)
make -f Makefile.host             # dw1_host: el mismo juego en la PC (Linux, para pruebas)
```

Otra ubicación de la decompilación: `DECOMP=/ruta/a/dw_decomp` (y `DW_DECOMP=` para `tools_patch_src.py`).
Antes de compilar para la 3DS después de regenerar `gamesrc/`: `rm -f build/*/gen/ovl_table*.o` y `make` sin `-j`.

### Estructura

| Carpeta | Qué hay |
|---|---|
| `tools_patch_src.py` | toma la decompilación y aplica los arreglos del port (gamesrc/) |
| `shim/psyq` | las bibliotecas de la PS1 (PsyQ) reescritas para el port: disco, mando, GPU, GTE, tarjeta |
| `snd/` | el chip de sonido de la PS1 en software |
| `rt/` | la parte de la 3DS: arranque, dibujo con el chip gráfico (citro3d), sonido, pantalla de abajo |
| `ui/panel.c` | la pantalla de abajo (mapa, menús, combate) |
| `pr/plugins/gpu_unai` | el dibujo por software de la PS1 (de PCSX ReARMed), para el arnés de PC |
| `host/` | el arnés de PC (`dw1_host`) para probar sin consola |
| `meta/` | ícono, cartel y datos del `.cia` |
| `gen/esp_records.c` | dónde cambia el parche al español el ejecutable (solo posiciones; los bytes se leen del disco) |

## Créditos

- Decompilación de Digimon World: [jype0/dw_decomp](https://github.com/jype0/dw_decomp) (licencia MIT, ver
  `LICENSE.dw_decomp`).
- Retraducción al español (no incluida, se aplica con su parcheador oficial): Dark_Kudoh, Loud Kuyuki y uzuhenry,
  [DW-ESP-retranslation](https://github.com/uzuhenry/DW-ESP-retranslation) (GPL-3.0).
- Dibujo por software de PS1: gpu_unai, de [PCSX ReARMed](https://github.com/notaz/pcsx_rearmed) (GPL v2).
- Herramientas de la 3DS: devkitPro, libctru, citro3d, Project_CTR (makerom), bannertool.

## Licencia

El código propio del port se publica bajo **GPL v2 o posterior** (ver `LICENSE`), compatible con las partes GPL que
incluye. Las partes de terceros conservan sus licencias.

*Digimon World* es propiedad de Bandai Namco. Este es un proyecto de fans, sin fines de lucro, no oficial y sin
relación con Bandai Namco ni con Nintendo.
