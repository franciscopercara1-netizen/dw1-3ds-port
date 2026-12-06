/* libpress: el decodificador de video de la PS1 (MDEC), en software.
 *
 * Las películas (.STR) traen cada imagen comprimida como un JPEG simplificado: bloques de 8x8 con coeficientes
 * (transformada del coseno) codificados con la tabla de longitud variable de MPEG-1, versión 2 de Sony.
 * En la PS1 el procesador decodifica la tabla (DecDCTvlc) y el chip MDEC hace el resto por tiras de 16 píxeles.
 * Acá:
 *   DecDCTvlc2  copia el flujo comprimido (con el ancho y el alto de la imagen) al búfer del juego;
 *   DecDCTin    decodifica la imagen entera a color (24 bits) en un búfer propio, ordenada por columnas de 16;
 *   DecDCTout   entrega la columna siguiente y llama al aviso del juego (que la sube a la VRAM y pide otra).
 * stream.c (CdRead2, StGetNext) lee los sectores de la película del disco al ritmo de la lectora. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"

void port_stream_frame_info(int *w, int *h, int *bytes);   /* stream.c: la última imagen entregada */

/* ---- la tabla de códigos (MPEG-1, coeficientes que no son el primero): código, largo, carrera, nivel ---- */
static const uint16_t vlc_code[111][2] = {
 { 0x3, 2 }, { 0x4, 4 }, { 0x5, 5 }, { 0x6, 7 }, { 0x26, 8 }, { 0x21, 8 }, { 0xa, 10 }, { 0x1d, 12 },
 { 0x18, 12 }, { 0x13, 12 }, { 0x10, 12 }, { 0x1a, 13 }, { 0x19, 13 }, { 0x18, 13 }, { 0x17, 13 }, { 0x1f, 14 },
 { 0x1e, 14 }, { 0x1d, 14 }, { 0x1c, 14 }, { 0x1b, 14 }, { 0x1a, 14 }, { 0x19, 14 }, { 0x18, 14 }, { 0x17, 14 },
 { 0x16, 14 }, { 0x15, 14 }, { 0x14, 14 }, { 0x13, 14 }, { 0x12, 14 }, { 0x11, 14 }, { 0x10, 14 }, { 0x18, 15 },
 { 0x17, 15 }, { 0x16, 15 }, { 0x15, 15 }, { 0x14, 15 }, { 0x13, 15 }, { 0x12, 15 }, { 0x11, 15 }, { 0x10, 15 },
 { 0x3, 3 }, { 0x6, 6 }, { 0x25, 8 }, { 0xc, 10 }, { 0x1b, 12 }, { 0x16, 13 }, { 0x15, 13 }, { 0x1f, 15 },
 { 0x1e, 15 }, { 0x1d, 15 }, { 0x1c, 15 }, { 0x1b, 15 }, { 0x1a, 15 }, { 0x19, 15 }, { 0x13, 16 }, { 0x12, 16 },
 { 0x11, 16 }, { 0x10, 16 }, { 0x5, 4 }, { 0x4, 7 }, { 0xb, 10 }, { 0x14, 12 }, { 0x14, 13 }, { 0x7, 5 },
 { 0x24, 8 }, { 0x1c, 12 }, { 0x13, 13 }, { 0x6, 5 }, { 0xf, 10 }, { 0x12, 12 }, { 0x7, 6 }, { 0x9, 10 },
 { 0x12, 13 }, { 0x5, 6 }, { 0x1e, 12 }, { 0x14, 16 }, { 0x4, 6 }, { 0x15, 12 }, { 0x7, 7 }, { 0x11, 12 },
 { 0x5, 7 }, { 0x11, 13 }, { 0x27, 8 }, { 0x10, 13 }, { 0x23, 8 }, { 0x1a, 16 }, { 0x22, 8 }, { 0x19, 16 },
 { 0x20, 8 }, { 0x18, 16 }, { 0xe, 10 }, { 0x17, 16 }, { 0xd, 10 }, { 0x16, 16 }, { 0x8, 10 }, { 0x15, 16 },
 { 0x1f, 12 }, { 0x1a, 12 }, { 0x19, 12 }, { 0x17, 12 }, { 0x16, 12 }, { 0x1f, 13 }, { 0x1e, 13 }, { 0x1d, 13 },
 { 0x1c, 13 }, { 0x1b, 13 }, { 0x1f, 16 }, { 0x1e, 16 }, { 0x1d, 16 }, { 0x1c, 16 }, { 0x1b, 16 },
};
static const uint8_t vlc_level[111] = {
  1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 1, 2,
  3, 4, 5, 1, 2, 3, 4, 1, 2, 3, 1, 2, 3, 1, 2, 3, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};
static const uint8_t vlc_run[111] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2,
  2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
 14, 14, 15, 15, 16, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
};
/* the standard intra quantization matrix (row order); [0] is the DC's (the MDEC uses 2) */
static const uint8_t qmat[64] = {
     2, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83,
};
static const uint8_t zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,
     7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

/* lookup tables: t1 on the first 8 bits (codes up to 8 bits, escape, end); t2 on bits 6..15 when the first 6 are 0
 * entry: len | run << 5 | level << 11; len 0 = invalid; level 0 with len 6 = escape; level 0 with len 2 = end */
#define E_ESC 0xFFFE
#define E_EOB 0xFFFF
static uint32_t t1[256], t2[1024];
static int tables_ready;
static void build_tables(void) {
    for (int i = 0; i < 111; i++) {
        uint32_t code = vlc_code[i][0], len = vlc_code[i][1];
        uint32_t e = len | (uint32_t)vlc_run[i] << 5 | (uint32_t)vlc_level[i] << 11;
        if (len <= 8) {
            uint32_t base = code << (8 - len);
            for (uint32_t k = 0; k < (1u << (8 - len)); k++) t1[base + k] = e;
        } else {   /* 000000xxxxxxxxxx: the next 10 bits */
            uint32_t base = code << (16 - len);   /* as a 16-bit value: the top 6 bits are 0 */
            for (uint32_t k = 0; k < (1u << (16 - len)); k++) t2[base + k] = e;
        }
    }
    for (uint32_t k = 0; k < 4; k++) t1[0x04 + k] = 6 | E_ESC << 11;   /* 000001: escape */
    for (uint32_t k = 0; k < 64; k++) t1[0x80 + k] = 2 | E_EOB << 11;  /* 10: end of block */
    tables_ready = 1;
}

/* ---- bits: 16-bit little-endian words, read from the top bit ---- */
typedef struct { const uint16_t *p, *end; uint64_t cache; int n; } Bits;
static inline void fill(Bits *b) {
    while (b->n <= 48) { b->cache |= (uint64_t)(b->p < b->end ? *b->p : 0) << (48 - b->n); b->p++; b->n += 16; }
}
static inline uint32_t peek(Bits *b, int k) { return (uint32_t)(b->cache >> (64 - k)); }
static inline void skip(Bits *b, int k) { b->cache <<= k; b->n -= k; }

/* ---- the inverse transform: 8x8 integer, rows then columns (Chen-Wang, 11-bit constants) ---- */
#define W1 2841   /* 2048 sqrt2 cos(k pi/16) */
#define W2 2676
#define W3 2408
#define W5 1609
#define W6 1108
#define W7 565
static void idct_row(int32_t *b) {
    int32_t x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = b[4] << 11) | (x2 = b[6]) | (x3 = b[2]) | (x4 = b[1]) | (x5 = b[7]) | (x6 = b[5]) | (x7 = b[3]))) {
        b[0] = b[1] = b[2] = b[3] = b[4] = b[5] = b[6] = b[7] = b[0] << 3;
        return;
    }
    x0 = (b[0] << 11) + 128;
    x8 = W7 * (x4 + x5); x4 = x8 + (W1 - W7) * x4; x5 = x8 - (W1 + W7) * x5;
    x8 = W3 * (x6 + x7); x6 = x8 - (W3 - W5) * x6; x7 = x8 - (W3 + W5) * x7;
    x8 = x0 + x1; x0 -= x1;
    x1 = W6 * (x3 + x2); x2 = x1 - (W2 + W6) * x2; x3 = x1 + (W2 - W6) * x3;
    x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7;
    x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8;
    b[0] = (x7 + x1) >> 8; b[1] = (x3 + x2) >> 8; b[2] = (x0 + x4) >> 8; b[3] = (x8 + x6) >> 8;
    b[4] = (x8 - x6) >> 8; b[5] = (x0 - x4) >> 8; b[6] = (x3 - x2) >> 8; b[7] = (x7 - x1) >> 8;
}
static inline int16_t clip_s8(int32_t v) { return (int16_t)(v < -128 ? -128 : v > 127 ? 127 : v); }
static void idct_col(const int32_t *b, int16_t *o) {
    int32_t x0, x1, x2, x3, x4, x5, x6, x7, x8;
    if (!((x1 = b[32] << 8) | (x2 = b[48]) | (x3 = b[16]) | (x4 = b[8]) | (x5 = b[56]) | (x6 = b[40]) | (x7 = b[24]))) {
        int16_t v = clip_s8((b[0] + 32) >> 6);
        for (int i = 0; i < 8; i++) o[i * 8] = v;
        return;
    }
    x0 = (b[0] << 8) + 8192;
    x8 = W7 * (x4 + x5) + 4; x4 = (x8 + (W1 - W7) * x4) >> 3; x5 = (x8 - (W1 + W7) * x5) >> 3;
    x8 = W3 * (x6 + x7) + 4; x6 = (x8 - (W3 - W5) * x6) >> 3; x7 = (x8 - (W3 + W5) * x7) >> 3;
    x8 = x0 + x1; x0 -= x1;
    x1 = W6 * (x3 + x2) + 4; x2 = (x1 - (W2 + W6) * x2) >> 3; x3 = (x1 + (W2 - W6) * x3) >> 3;
    x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7;
    x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8;
    o[0] = clip_s8((x7 + x1) >> 14); o[8] = clip_s8((x3 + x2) >> 14); o[16] = clip_s8((x0 + x4) >> 14);
    o[24] = clip_s8((x8 + x6) >> 14); o[32] = clip_s8((x8 - x6) >> 14); o[40] = clip_s8((x0 - x4) >> 14);
    o[48] = clip_s8((x3 - x2) >> 14); o[56] = clip_s8((x7 - x1) >> 14);
}
static void idct(int32_t *blk, int16_t *out) {
    for (int i = 0; i < 8; i++) idct_row(blk + i * 8);
    for (int i = 0; i < 8; i++) idct_col(blk + i, out + i);
}

/* ---- one image ---- */
static uint8_t *pic;          /* the decoded image, 24 bits, in columns of 16 pixels (each column: rows of 48 bytes) */
static int pic_w, pic_h, pic_cap, col_next;

static int decode_block(Bits *b, int qscale, int16_t *out) {
    int32_t blk[64];
    memset(blk, 0, sizeof blk);
    fill(b);
    int dc = (int32_t)(peek(b, 10) << 22) >> 22;   /* version 2: the DC as a plain 10-bit number */
    skip(b, 10);
    blk[0] = dc * qmat[0];
    for (int i = 0;;) {
        fill(b);
        uint32_t top = peek(b, 16), e = t1[top >> 8];
        if ((top >> 10) == 0) e = t2[top & 1023];
        int len = (int)(e & 31);
        if (!len) return -1;
        uint32_t lv = e >> 11;
        if (lv == E_EOB) { skip(b, 2); break; }
        int run, level;
        if (lv == E_ESC) {
            skip(b, 6);
            run = (int)peek(b, 6); skip(b, 6);
            level = (int32_t)(peek(b, 10) << 22) >> 22; skip(b, 10);
        } else {
            skip(b, len);
            run = (int)((e >> 5) & 63);
            level = (int)lv;
            if (peek(b, 1)) level = -level;
            skip(b, 1);
        }
        i += run + 1;
        if (i > 63) return -1;
        int j = zigzag[i];
        int c = (level * qmat[j] * qscale + (level < 0 ? -4 : 4)) / 8;
        blk[j] = c < -1024 ? -1024 : c > 1023 ? 1023 : c;   /* the MDEC saturates to 11 bits */
    }
    idct(blk, out);
    return 0;
}

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void decode_picture(const uint8_t *data, int bytes, int w, int h) {
    if (!tables_ready) build_tables();
    int mbw = (w + 15) / 16, mbh = (h + 15) / 16;
    int need = mbw * 16 * mbh * 16 * 3;
    if (need > pic_cap) { free(pic); pic = malloc((size_t)need); pic_cap = pic ? need : 0; }
    if (!pic) return;
    pic_w = mbw * 16; pic_h = h;
    col_next = 0;
    const uint16_t *hw = (const uint16_t *)data;
    int qscale = hw[2] & 63;
    Bits b = { hw + 4, hw + bytes / 2, 0, 0 };
    int16_t blocks[6][64];
    int failed = 0;
    for (int mx = 0; mx < mbw; mx++)
        for (int my = 0; my < mbh; my++) {
            if (!failed) {
                for (int k = 0; k < 6 && !failed; k++)   /* order: Cr, Cb, Y1, Y2, Y3, Y4 */
                    if (decode_block(&b, qscale, blocks[k]) < 0) { failed = 1; port_log("MDEC: error en %d,%d bloque %d (%dx%d, %d bytes)\n", mx, my, k, w, h, bytes); }
            }
            if (failed) memset(blocks, 0, sizeof blocks);
            uint8_t *col = pic + (size_t)mx * 16 * mbh * 16 * 3;
            for (int y = 0; y < 16; y++) {
                int py = my * 16 + y;
                if (py >= mbh * 16) break;
                uint8_t *d = col + (size_t)py * 48;
                for (int x = 0; x < 16; x++) {
                    int cr = blocks[0][(y >> 1) * 8 + (x >> 1)], cb = blocks[1][(y >> 1) * 8 + (x >> 1)];
                    const int16_t *yb = blocks[2 + (y >> 3) * 2 + (x >> 3)];
                    int Y = yb[(y & 7) * 8 + (x & 7)] + 128;
                    d[x * 3 + 0] = clamp8(Y + ((359 * cr) >> 8));
                    d[x * 3 + 1] = clamp8(Y - ((88 * cb + 183 * cr) >> 8));
                    d[x * 3 + 2] = clamp8(Y + ((454 * cb) >> 8));
                }
            }
        }
    pic_h = mbh * 16;   /* columns are whole macroblocks tall */
    (void)w;
}

static void (*out_cb)(void);
static int out_mode, in_cb, out_pending;

void DecDCTReset(int mode) { (void)mode; col_next = 0; }
void DecDCTvlcBuild(u_short *table) { (void)table; }
/* "decodes the variable-length codes": here, a copy of the compressed image with its size in front */
int DecDCTvlc2(u_long *bs, u_long *buf, void *table) {
    (void)table;
    int w, h, bytes;
    port_stream_frame_info(&w, &h, &bytes);
    uint32_t *o = (uint32_t *)buf;
    o[0] = (uint32_t)w; o[1] = (uint32_t)h; o[2] = (uint32_t)bytes;
    memcpy(o + 3, bs, (size_t)bytes);
    return 0;
}
int DecDCTvlc(u_long *bs, u_long *buf) { return DecDCTvlc2(bs, buf, NULL); }
void DecDCTin(u_long *buf, int mode) {
    const uint32_t *in = (const uint32_t *)buf;
    out_mode = mode;
    decode_picture((const uint8_t *)(in + 3), (int)in[2], (int)in[0], (int)in[1]);
}
/* the next 16-pixel column; size in words. The game's callback uploads it and asks for the next one: those
 * requests are answered in a loop here, not by recursion (so a column is uploaded before its buffer is reused) */
void DecDCTout(u_long *buf, int size) {
    if (pic && col_next * 16 < pic_w) {
        const uint8_t *src = pic + (size_t)col_next * 16 * pic_h * 3;
        int bytes = size * 4;
        if (out_mode & 1) {   /* 24 bits */
            int max = 48 * pic_h;
            memcpy(buf, src, (size_t)(bytes < max ? bytes : max));
        } else {              /* 15 bits */
            uint16_t *d = (uint16_t *)buf;
            int n = bytes / 2;
            if (n > 16 * pic_h) n = 16 * pic_h;
            for (int i = 0; i < n; i++)
                d[i] = (uint16_t)(src[i * 3] >> 3 | (src[i * 3 + 1] >> 3) << 5 | (src[i * 3 + 2] >> 3) << 10);
        }
        col_next++;
    }
    out_pending = 1;
    if (in_cb) return;
    while (out_pending) {
        out_pending = 0;
        if (!out_cb) break;
        in_cb = 1;
        out_cb();
        in_cb = 0;
    }
}
int DecDCToutCallback(void (*f)(void)) { out_cb = f; return 0; }
