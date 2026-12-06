/* El archivo del procesador de sonido (sdmc:/3ds/dspfirm.cdc) sacado de la propia consola, la primera vez, para no
 * tener que ponerlo a mano. El menú HOME de la consola lleva ese programa adentro de su código: se lee el código
 * del menú HOME (en la NAND, el archivo ".code" de su ExeFS), se descomprime (la compresión "LZ hacia atrás" del
 * código de la 3DS) y se busca la marca 'DSP1'; el archivo empieza 0x100 bytes antes (la firma) y su tamaño está
 * después de la marca (3dbrew: DSP Binary). Es lo mismo que hacen las apps DSP1 o la opción de Rosalina, sin
 * salir del juego. Nada sale de la consola. */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DSPFIRM "sdmc:/3ds/dspfirm.cdc"

/* the console's code compression: read backwards from the end; the last 8 bytes say where the compressed part
 * starts and how much bigger the result is */
static int code_decompress(const uint8_t *in, uint32_t insize, uint8_t *out, uint32_t outsize) {
    if (insize < 8) return -1;
    uint32_t top_bottom = in[insize - 8] | in[insize - 7] << 8 | in[insize - 6] << 16 | (uint32_t)in[insize - 5] << 24;
    uint32_t index = insize - ((top_bottom >> 24) & 0xFF), stop = insize - (top_bottom & 0xFFFFFF), o = outsize;
    if ((top_bottom & 0xFFFFFF) > insize) return -1;
    memset(out, 0, outsize);
    memcpy(out, in, insize);
    while (index > stop) {
        uint8_t ctl = in[--index];
        for (int i = 0; i < 8 && index > stop && o > 0; i++, ctl <<= 1) {
            if (ctl & 0x80) {   /* a copy of earlier (later in the file) bytes */
                if (index < 2) return -1;
                index -= 2;
                uint32_t seg = in[index] | in[index + 1] << 8, len = ((seg >> 12) & 15) + 3, off = (seg & 0x0FFF) + 2;
                if (o < len) return -1;
                for (uint32_t j = 0; j < len; j++) { if (o + off >= outsize) return -1; out[o - 1] = out[o + off]; o--; }
            } else {
                if (o < 1) return -1;
                out[--o] = in[--index];
            }
        }
    }
    return 0;
}

static int dump_from(u64 tid) {
    u32 apath[4] = { (u32)tid, (u32)(tid >> 32), MEDIATYPE_NAND, 0 };
    static const u32 fpath[5] = { 0, 0, 2, 0x646F632E, 0x00000065 };   /* ExeFS, ".code" */
    FS_Path a = { PATH_BINARY, sizeof apath, apath }, f = { PATH_BINARY, sizeof fpath, fpath };
    Handle h;
    if (R_FAILED(FSUSER_OpenFileDirectly(&h, ARCHIVE_SAVEDATA_AND_CONTENT, a, f, FS_OPEN_READ, 0))) return 0;
    u64 size = 0;
    int ok = 0;
    uint8_t *in = NULL, *out = NULL;
    if (R_SUCCEEDED(FSFILE_GetSize(h, &size)) && size > 8 && size < 0x1000000 && (in = malloc((size_t)size))) {
        u32 got = 0;
        if (R_SUCCEEDED(FSFILE_Read(h, &got, 0, in, (u32)size)) && got == size) {
            uint32_t extra = in[size - 4] | in[size - 3] << 8 | in[size - 2] << 16 | (uint32_t)in[size - 1] << 24;
            uint32_t outsize = (uint32_t)size + extra;
            if (extra < 0x2000000 && (out = malloc(outsize)) && code_decompress(in, (uint32_t)size, out, outsize) == 0) {
                for (uint32_t p = 0x100; p + 8 <= outsize; p += 4) {   /* (the firmware sits aligned) */
                    if (memcmp(out + p, "DSP1", 4)) continue;
                    uint32_t len = out[p + 4] | out[p + 5] << 8 | out[p + 6] << 16 | (uint32_t)out[p + 7] << 24;
                    if (len < 0x300 || len > 0x80000 || p - 0x100 + len > outsize) continue;
                    FILE *w = fopen(DSPFIRM, "wb");
                    if (w) { ok = fwrite(out + p - 0x100, 1, len, w) == len; fclose(w); if (!ok) remove(DSPFIRM); }
                    break;
                }
            }
        }
    }
    free(out); free(in);
    FSFILE_Close(h);
    return ok;
}

/* 1 if the file is there (it was, or it was just made) */
int port_dspfirm_ensure(void) {
    FILE *t = fopen(DSPFIRM, "rb");
    if (t) { fclose(t); return 1; }
    static const u64 HOME[] = {   /* the HOME menu of each region */
        0x0004003000008F02ULL, 0x0004003000008202ULL, 0x0004003000009802ULL,
        0x000400300000A102ULL, 0x000400300000A902ULL, 0x000400300000B102ULL,
    };
    mkdir("sdmc:/3ds", 0777);
    for (unsigned i = 0; i < sizeof HOME / sizeof HOME[0]; i++) if (dump_from(HOME[i])) return 1;
    return 0;
}
