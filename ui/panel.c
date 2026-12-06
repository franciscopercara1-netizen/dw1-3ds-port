/* El panel de la pantalla de abajo: datos del Digimon, técnicas, evolución, mapa e información, y en combate la vida,
 * la barra del ataque final y las órdenes (tocando).
 *
 * Todo lo que se ve sale del propio juego: la letra (GLYPH_DATA, en español si el disco tiene el parche), los íconos,
 * barras y carteles de ETCDAT\ETCTIM.BIN (los mismos que usa la pantalla de datos del juego, con sus coordenadas de
 * game_menu.c), el fondo verde del título (ETCNA\TITLE2.TIM, oscurecido) y la figura del compañero (su modelo, en su
 * pose del momento, con los colores de su textura). Las imágenes se leen del disco una vez, a una copia privada de la
 * VRAM de la PS1 (pv): así no importa qué haya en la VRAM del juego en cada momento.
 *
 * Se compila con el juego (tiene acceso a sus variables). El sistema llama a panel_render cada tanto con un búfer de
 * 320x240 (RGB565, por filas); devuelve 1 si la imagen cambió (solo entonces hay que mostrarla: ahorra batería).
 * panel_touch(x, y) atiende un toque. En combate el panel muestra el combate. */
#include <dw/entity.h>
#include <dw/params.h>
#include <dw/combat.h>
#include <dw/move.h>
#include <dw/input.h>
#include <dw/ui.h>
#include <dw/tamer.h>
#include <libcd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
float sqrtf(float);   /* (math.h does not mix with the PsyQ headers on the 3DS) */
#include "../shim/psyq/port_tmd.h"

extern uint16_t CHAR_TO_GLYPH_TABLE[];
typedef struct { uint16_t pixelData[11]; } PanelGlyph;
extern PanelGlyph GLYPH_DATA[];
extern int8_t GAME_STATE;
extern int32_t MONEY;
extern char *MOVE_NAMES[];
extern char *BTL_COMMAND_NAMES[];
extern uint8_t EQUIPPED_MOVES[4];
extern uint16_t PLAYTIME_FRAMES;
int32_t entityGetTechFromAnim(Entity *entity, int32_t anim);
int32_t hasMove(int32_t moveId);
void playSound(int32_t vabId, int32_t soundId);
void GsGetLw(GsCOORDINATE2 *m, MATRIX *out);
int port_disc_read(uint32_t lba, uint32_t count, void *buf);
const uint16_t *port_gpu_vram(void);
extern volatile uint32_t port_vsync_count;
extern int port_esp;
int port_hw __attribute__((weak));
int port_audio_running(void) __attribute__((weak));   /* rt/audio3ds.c (3DS) */
extern int port_test_battle;
extern uint8_t CURRENT_SCREEN;

#define NUM_GLYPHS 992
#define W 320
#define H 240
#define RGB(r, g, b) (uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | ((b) >> 3))

/* colours (RGB565): the game's own (window blue, text, its bars) */
#define C_TEXT   RGB(240, 240, 240)
#define C_YELLOW RGB(248, 224, 80)
#define C_GREY   RGB(130, 140, 150)
#define C_DIM    RGB(90, 100, 110)
#define C_SHADOW RGB(8, 8, 16)
#define C_EDGE   RGB(112, 208, 240)
#define C_EDGE2  RGB(40, 72, 112)
#define C_INSET  RGB(53, 75, 92)        /* renderInsetBox: 0x35 0x4b 0x5c */
#define C_INSET_D RGB(2, 2, 2)
#define C_INSET_L RGB(105, 135, 160)    /* 0xa08769 (BGR) */
#define C_TEAL   RGB(50, 200, 200)      /* renderDigimonStatsBar: 0x32 0xc8 0xc8 */
#define C_VIRUS  RGB(200, 200, 60)
#define C_BARBG  RGB(24, 32, 44)

static uint16_t *fb;
uint32_t panel_info_fps, panel_info_battery, panel_info_charging;   /* the system fills these */

/* ================= drawing ================= */
static inline void px(int x, int y, uint16_t c) { if ((unsigned)x < W && (unsigned)y < H) fb[y * W + x] = c; }
static void rect(int x, int y, int w, int h, uint16_t c) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int j = y; j < y1; j++) {
        uint16_t *p = fb + j * W + x;
        for (int i = x; i < x1; i++) *p++ = c;
    }
}
/* c over what is there at 3/4 (two halvings: fast, for the big windows) */
static void shade34(int x, int y, int w, int h, uint16_t c) {
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    uint16_t ch = (uint16_t)((c & 0xF7DE) >> 1);
    for (int j = y; j < y1; j++) {
        uint16_t *p = fb + j * W + x;
        for (int i = x; i < x1; i++, p++) {
            uint16_t h2 = (uint16_t)(ch + ((*p & 0xF7DE) >> 1));
            *p = (uint16_t)(ch + ((h2 & 0xF7DE) >> 1));
        }
    }
}
/* c at strength a/256 over what is there */
static void blend(int x, int y, int w, int h, uint16_t c, int a) {
    int cr = c >> 11, cg = (c >> 5) & 63, cb = c & 31;
    for (int j = y; j < y + h; j++) {
        if (j < 0 || j >= H) continue;
        for (int i = x; i < x + w; i++) {
            if (i < 0 || i >= W) continue;
            uint16_t d = fb[j * W + i];
            int r = d >> 11, g = (d >> 5) & 63, b = d & 31;
            r += ((cr - r) * a) >> 8; g += ((cg - g) * a) >> 8; b += ((cb - b) * a) >> 8;
            fb[j * W + i] = (uint16_t)(r << 11 | g << 5 | b);
        }
    }
}
static void hline(int x, int y, int w, uint16_t c) { rect(x, y, w, 1, c); }
static void vline(int x, int y, int h, uint16_t c) { rect(x, y, 1, h, c); }
/* the game's windows: translucent blue with a light double edge */
static void box_ps1(int x, int y, int w, int h) {
    blend(x, y, w, h, RGB(16, 30, 52), 200);
    hline(x, y, w, C_EDGE); hline(x, y + h - 1, w, C_EDGE); vline(x, y, h, C_EDGE); vline(x + w - 1, y, h, C_EDGE);
    hline(x + 1, y + 1, w - 2, C_EDGE2); hline(x + 1, y + h - 2, w - 2, C_EDGE2);
    vline(x + 1, y + 1, h - 2, C_EDGE2); vline(x + w - 2, y + 1, h - 2, C_EDGE2);
}
static void box(int x, int y, int w, int h);
static void box_lit(int x, int y, int w, int h);
static int look = 2;   /* the look the user chose (04-12): the PS1 one, with more colour */
static void popup(int x, int y, int w, int h) { rect(x, y, w, h, RGB(12, 22, 40)); box(x, y, w, h); }
static void box_lit_ps1(int x, int y, int w, int h) {   /* a selected tab or button */
    box_ps1(x, y, w, h);
    blend(x + 2, y + 2, w - 4, h - 4, RGB(60, 110, 160), 120);
}
/* renderInsetBox: a sunken field */
static void inset(int x, int y, int w, int h) {
    rect(x, y, w, h, C_INSET);
    hline(x, y, w, C_INSET_D); vline(x, y, h, C_INSET_D);
    hline(x, y + h - 1, w, C_INSET_L); vline(x + w - 1, y, h, C_INSET_L);
}
/* the slot of a bar, as the 41: a dark inside with a blue frame */
static void frame_bar(int x, int y, int w, int h) { rect(x - 1, y - 1, w + 2, h + 2, C_EDGE2); rect(x, y, w, h, RGB(10, 18, 30)); }
static void sepline(int x, int y, int w) { hline(x, y, w, C_EDGE2); hline(x, y + 1, w, C_EDGE); hline(x, y + 2, w, C_EDGE2); }

/* ================= the game's images ================= */
static uint16_t *pv;              /* private copy of the VRAM: only the rectangles of the images read */
static uint16_t *bg;              /* the background, 320x240 */
static int assets_state;          /* 0 not yet, 1 ready, -1 failed */

static uint16_t c565(uint16_t c) {
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return (uint16_t)(r << 11 | (g << 1 | g >> 4) << 5 | b);
}
static void *read_file(const char *path, uint32_t *size) {
    CdlFILE f;
    if (!CdSearchFile(&f, (char *)path)) return NULL;
    uint32_t n = (f.size + 2047) / 2048;
    uint8_t *buf = malloc(n * 2048);
    if (!buf) return NULL;
    if (!port_disc_read((uint32_t)CdPosToInt(&f.pos), n, buf)) { free(buf); return NULL; }
    *size = f.size;
    return buf;
}
static void put_rect(int x, int y, int w, int h, const uint8_t *src) {
    for (int j = 0; j < h; j++)
        if (y + j >= 0 && y + j < 512)
            for (int i = 0; i < w; i++)
                if (x + i >= 0 && x + i < 1024) pv[(y + j) * 1024 + x + i] = (uint16_t)(src[(j * w + i) * 2] | src[(j * w + i) * 2 + 1] << 8);
}
/* every TIM in the file (ETCTIM.BIN is several in a row) to its place in pv */
static void load_tims(const uint8_t *b, uint32_t size) {
    uint32_t o = 0;
    while (o + 8 <= size) {
        uint32_t id = b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (uint32_t)b[o + 3] << 24;
        if (id != 0x10) { o += 4; continue; }
        uint32_t fl = b[o + 4], p = o + 8;
        if (fl & 8) {
            uint32_t len = b[p] | b[p + 1] << 8 | b[p + 2] << 16;
            put_rect(b[p + 4] | b[p + 5] << 8, b[p + 6] | b[p + 7] << 8, b[p + 8] | b[p + 9] << 8, b[p + 10] | b[p + 11] << 8, b + p + 12);
            p += len;
        }
        uint32_t len = b[p] | b[p + 1] << 8 | b[p + 2] << 16;
        put_rect(b[p + 4] | b[p + 5] << 8, b[p + 6] | b[p + 7] << 8, b[p + 8] | b[p + 9] << 8, b[p + 10] | b[p + 11] << 8, b + p + 12);
        o = p + len;
    }
}
static void load_assets(void) {
    assets_state = -1;
    pv = calloc(1024 * 512, 2);
    bg = malloc(W * H * 2);
    if (!pv || !bg) return;
    uint32_t sz;
    uint8_t *b = read_file("\\ETCDAT\\ETCTIM.BIN;1", &sz);
    if (!b) return;
    load_tims(b, sz);
    free(b);
    /* the title's green digital world (8 bits, at 768,0, colours at 0,480), darkened */
    b = read_file("\\ETCNA\\TITLE2.TIM;1", &sz);
    if (b) {
        uint32_t clen = b[8] | b[9] << 8 | b[10] << 16;
        const uint8_t *clut = b + 8 + 12, *img = b + 8 + clen + 12;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t i = img[y * 320 + x];
                uint16_t c = (uint16_t)(clut[i * 2] | clut[i * 2 + 1] << 8);
                int r = c & 31, g = (c >> 5) & 31, bl = (c >> 10) & 31;
                r = r * 5 / 16; g = g * 6 / 16; bl = bl * 6 / 16 + 2;
                bg[y * W + x] = (uint16_t)(r << 11 | (g << 1) << 5 | bl);
            }
        free(b);
        /* the logo (bottom right) and the credits (bottom left) would show through: the grid above them is
         * repeated there */
        for (int y = 164; y < H; y++)
            for (int x = 0; x < W; x++)
                if ((x >= 170 && y < 206) || y >= 206) bg[y * W + x] = bg[(y - 72) * W + x];
    } else
        for (int i = 0; i < W * H; i++) bg[i] = RGB(8, 16, 28);
    assets_state = 1;
}

/* one sprite of the game: page (tpx, tpy) in 4 bits (mode 0) or 8 bits (mode 1), at (u, v), with the colours at
 * (cx, cy); drawn at (dx, dy) with size dw x dh (scaled if not w x h). Colour 0 is transparent, as on the PS1 */
static void spr_s(int tpx, int tpy, int mode, int u, int v, int w, int h, int cx, int cy, int dx, int dy, int dw, int dh) {
    if (assets_state != 1) return;
    const uint16_t *clut = &pv[cy * 1024 + cx];
    for (int j = 0; j < dh; j++) {
        int sy = tpy + v + j * h / dh, y = dy + j;
        if (y < 0 || y >= H || sy < 0 || sy >= 512) continue;
        for (int i = 0; i < dw; i++) {
            int su = u + i * w / dw, x = dx + i;
            if (x < 0 || x >= W) continue;
            uint16_t c;
            if (mode == 0) { uint16_t t = pv[sy * 1024 + ((tpx + (su >> 2)) & 1023)]; c = clut[(t >> ((su & 3) * 4)) & 15]; }
            else if (mode == 1) { uint16_t t = pv[sy * 1024 + ((tpx + (su >> 1)) & 1023)]; c = clut[(t >> ((su & 1) * 8)) & 255]; }
            else c = pv[sy * 1024 + ((tpx + su) & 1023)];
            if (c) fb[y * W + x] = c565(c);
        }
    }
}
/* the same sprite as a silhouette: every pixel that is not transparent in colour c */
static void spr_sil(int tpx, int tpy, int u, int v, int w, int h, int cx, int cy, int dx, int dy, int dw, int dh, uint16_t c) {
    if (assets_state != 1) return;
    const uint16_t *clut = &pv[cy * 1024 + cx];
    for (int j = 0; j < dh; j++) {
        int sy = tpy + v + j * h / dh, y = dy + j;
        if (y < 0 || y >= H || sy < 0 || sy >= 512) continue;
        for (int i = 0; i < dw; i++) {
            int su = u + i * w / dw, x = dx + i;
            if (x < 0 || x >= W) continue;
            uint16_t t = pv[sy * 1024 + ((tpx + (su >> 2)) & 1023)];
            if (clut[(t >> ((su & 3) * 4)) & 15]) fb[y * W + x] = c;
        }
    }
}
static void spr(int tpx, int tpy, int u, int v, int w, int h, int cx, int cy, int dx, int dy) {
    spr_s(tpx, tpy, 0, u, v, w, h, cx, cy, dx, dy, w, h);
}
/* the status screen's page (SYSTEM_W: tpage 5 = 320,0; its colours at 96,488 + row) */
static void sys(int u, int v, int w, int h, int row, int dx, int dy) { spr(320, 0, u, v, w, h, 96, 488 + row, dx, dy); }
/* the battle page (BI_IN: 896,256; colours at 256, row) */
static void btl(int u, int v, int w, int h, int cy, int dx, int dy) { spr(896, 256, u, v, w, h, 256, cy, dx, dy); }

/* ================= letters ================= */
static int16_t glyph_cache_code[64], glyph_cache_n[64];
static int glyph_index(uint16_t code) {
    int h = (code * 7) & 63;
    if (glyph_cache_code[h] == (int16_t)code && glyph_cache_n[h]) return glyph_cache_n[h] - 1;
    int n;
    for (n = 0; n < NUM_GLYPHS - 1; n++) if (CHAR_TO_GLYPH_TABLE[n] == code) break;
    if (n == NUM_GLYPHS - 1) n = -1;
    glyph_cache_code[h] = (int16_t)code; glyph_cache_n[h] = (int16_t)(n + 1);
    return n;
}
static int adv(void) { return port_esp ? 8 : 12; }
/* one glyph of the game's font (SJIS code), 12x11, with the game's dark shadow; returns the advance */
static int glyph(int x, int y, uint16_t code, uint16_t c) {
    if (code == 0x8140) return adv();
    int n = glyph_index(code);
    if (n < 0) return adv();
    const uint16_t *p = GLYPH_DATA[n].pixelData;
    for (int r = 0; r < 11; r++)
        for (int b = 0; b < 12; b++)
            if (!(p[r] & (0x8000 >> b))) { px(x + b + 1, y + r + 1, C_SHADOW); }
    for (int r = 0; r < 11; r++)
        for (int b = 0; b < 12; b++)
            if (!(p[r] & (0x8000 >> b))) px(x + b, y + r, c);
    return adv();
}
/* a string of the game (SJIS; control codes are skipped) */
static int text_sjis(int x, int y, const char *s, uint16_t c) {
    const uint8_t *p = (const uint8_t *)s;
    while (p && *p) {
        if (*p < 0x80) { p++; continue; }
        if (!p[1]) break;
        x += glyph(x, y, (uint16_t)(p[0] << 8 | p[1]), c);
        p += 2;
    }
    return x;
}
static int text_sjis_max(int x, int y, const char *s, uint16_t c, int maxw) {   /* cut to fit */
    const uint8_t *p = (const uint8_t *)s;
    int x0 = x;
    while (p && *p) {
        if (*p < 0x80) { p++; continue; }
        if (!p[1] || x + adv() > x0 + maxw) break;
        x += glyph(x, y, (uint16_t)(p[0] << 8 | p[1]), c);
        p += 2;
    }
    return x;
}
static int sjis_width(const char *s) {
    int n = 0;
    for (const uint8_t *p = (const uint8_t *)s; p && *p; ) { if (*p < 0x80) { p++; continue; } if (!p[1]) break; n++; p += 2; }
    return n * adv();
}
/* our own labels (UTF-8, Spanish) in the game's letters */
static uint16_t sjis_of(uint32_t u) {
    if (u >= 'A' && u <= 'Z') return (uint16_t)(0x8260 + (u - 'A'));
    if (u >= 'a' && u <= 'z') return (uint16_t)(0x8281 + (u - 'a'));
    if (u >= '0' && u <= '9') return (uint16_t)(0x824F + (u - '0'));
    switch (u) {
    case '.': return 0x8142; case ',': return 0x8141; case ':': return 0x8146; case '/': return 0x815E;
    case '-': return 0x817C; case '%': return 0x8193; case '(': return 0x8169; case ')': return 0x816A;
    case '!': return 0x8149; case '?': return 0x8148; case '+': return 0x817B; case 0x25A1: return 0x81A0;
    case 0xE1: return port_esp ? 0x8367 : 0x8281; case 0xE9: return port_esp ? 0x8347 : 0x8285;
    case 0xED: return port_esp ? 0x8369 : 0x8289; case 0xF3: return port_esp ? 0x836A : 0x828F;
    case 0xFA: return port_esp ? 0x836B : 0x8295; case 0xF1: return port_esp ? 0x836C : 0x828E;
    case 0xBF: return port_esp ? 0x82A0 : 0x8148; case 0xA1: return port_esp ? 0x82A2 : 0x8149;
    case 0xD3: return 0x826E;   /* Ó: O */
    default: return 0x8140;
    }
}
static uint32_t next_utf8(const uint8_t **pp) {
    const uint8_t *p = *pp;
    uint32_t u = *p++;
    if (u >= 0xE0 && p[0] && p[1]) { u = (u & 0x0F) << 12 | (p[0] & 0x3F) << 6 | (p[1] & 0x3F); p += 2; }
    else if (u >= 0xC0 && *p) { u = (u & 0x1F) << 6 | (*p++ & 0x3F); }
    *pp = p;
    return u;
}
static int text(int x, int y, const char *s, uint16_t c) {
    const uint8_t *p = (const uint8_t *)s;
    while (*p) x += glyph(x, y, sjis_of(next_utf8(&p)), c);
    return x;
}
static int text_width(const char *s) {
    int n = 0;
    for (const uint8_t *p = (const uint8_t *)s; *p; ) { next_utf8(&p); n++; }
    return n * adv();
}
static void text_r(int xr, int y, const char *s, uint16_t c) { text(xr - text_width(s), y, s, c); }
static void text_c(int xc, int y, const char *s, uint16_t c) { text(xc - text_width(s) / 2, y, s, c); }
static char *itoa_(int v, char *o) {
    char b[16];
    int n = 0, neg = v < 0;
    if (neg) v = -v;
    do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 12);
    int k = 0;
    if (neg) o[k++] = '-';
    while (n) o[k++] = b[--n];
    o[k] = 0;
    return o;
}
static int num(int x, int y, int v, uint16_t c) { char b[16]; return text(x, y, itoa_(v, b), c); }
static void num_r(int xr, int y, int v, uint16_t c) { char b[16]; text_r(xr, y, itoa_(v, b), c); }
static void cat_num(char *s, int v) { char b[16]; strcat(s, itoa_(v, b)); }

/* ================= bars ================= */
static void bar_grad(int x, int y, int w, int h, int v, int max, uint16_t c0, uint16_t c1) {
    rect(x, y, w, h, C_BARBG);
    hline(x, y + h, w, C_EDGE2);
    if (max <= 0 || v <= 0) return;
    int f = (v > max ? max : v) * w / max;
    int r0 = c0 >> 11, g0 = (c0 >> 5) & 63, b0 = c0 & 31, r1 = c1 >> 11, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    for (int i = 0; i < f; i++) {
        int r = r0 + (r1 - r0) * i / w, g = g0 + (g1 - g0) * i / w, b = b0 + (b1 - b0) * i / w;
        rect(x + i, y, 1, h, (uint16_t)(r << 11 | g << 5 | b));
    }
    hline(x, y, f, (uint16_t)(c1 | 0x8410));   /* a light top edge */
}
#define HP_BAR(x, y, w, h, v, m) bar_grad(x, y, w, h, v, m, RGB(200, 40, 100), RGB(250, 170, 210))
#define MP_BAR(x, y, w, h, v, m) bar_grad(x, y, w, h, v, m, RGB(40, 80, 170), RGB(170, 210, 250))

/* ================= the partner's picture =================
 * Its model with its own texture (read from the game's VRAM), lit from the front, seen a little from the side. It is
 * drawn once into a small picture (fig) while the partner stands still (its idle animation), and that picture is
 * shown from then on: it does not follow the model's animations, and costs nothing per frame. It is drawn again when
 * the partner changes (evolution) or the tab is opened again. */
#define MAXP 900
typedef struct { float x[4], y[4], u[4], v[4]; float z, nx, ny, nz; const int16_t *key[4]; uint16_t tpage, clut, col; uint8_t nv, tex, k, kv[4]; } FPoly;
static FPoly polys[MAXP];
static int npolys;
static double vm[3][3], vt[3];   /* the current bone: model -> view */
static const uint16_t *vram_now;
#define FW 92
#define FH 82
static uint16_t fig[FW * FH];    /* 0 = transparent */
static uint16_t *tbuf = fig;     /* where render_fig draws, and its size */
static int tw = FW, th = FH;
static double fig_pitch = 0.20;   /* how much from above (radians) */
static int fig_type = -1, fig_ready, fig_wait;

static uint16_t texel(int tpage, int clut, int u, int v) {
    int tx = (tpage & 15) * 64, ty = ((tpage >> 4) & 1) * 256, mode = (tpage >> 7) & 3;
    int cx = (clut & 63) * 16, cy = (clut >> 6) & 511;
    u &= 255; v &= 255;
    if (mode == 0) { uint16_t t = vram_now[((ty + v) & 511) * 1024 + ((tx + (u >> 2)) & 1023)]; return vram_now[cy * 1024 + ((cx + ((t >> ((u & 3) * 4)) & 15)) & 1023)]; }
    if (mode == 1) { uint16_t t = vram_now[((ty + v) & 511) * 1024 + ((tx + (u >> 1)) & 1023)]; return vram_now[cy * 1024 + ((cx + ((t >> ((u & 1) * 8)) & 255)) & 1023)]; }
    return vram_now[((ty + v) & 511) * 1024 + ((tx + u) & 1023)];
}
static void collect(void *ctx, const PortTmdPoly *p) {
    (void)ctx;
    if (npolys >= MAXP) return;
    FPoly *f = &polys[npolys];
    double X[4], Y[4], Z[4];
    for (int k = 0; k < p->nv; k++) {
        double a = p->v[k][0], b = p->v[k][1], c = p->v[k][2];
        X[k] = (vm[0][0] * a + vm[0][1] * b + vm[0][2] * c) / 4096 + vt[0];
        Y[k] = (vm[1][0] * a + vm[1][1] * b + vm[1][2] * c) / 4096 + vt[1];
        Z[k] = (vm[2][0] * a + vm[2][1] * b + vm[2][2] * c) / 4096 + vt[2];
    }
    /* the face's facing (view space: the camera looks along +z, y down) and its light */
    double ax = X[1] - X[0], ay = Y[1] - Y[0], az = Z[1] - Z[0], bx = X[2] - X[0], by = Y[2] - Y[0], bz = Z[2] - Z[0];
    double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    if (nz > 0) return;
    double len = __builtin_sqrt(nx * nx + ny * ny + nz * nz);
    if (len <= 0) return;
    double li = (-nz * 0.80 - ny * 0.45 - nx * 0.30) / len;   /* light from the front, above, a little left */
    if (li < 0) li = 0;
    double k = 0.62 + 0.50 * li;
    if (k > 1.15) k = 1.15;
    f->k = (uint8_t)(k * 200);
    f->nx = (float)(nx / len); f->ny = (float)(ny / len); f->nz = (float)(nz / len);
    for (int q = 0; q < p->nv; q++) f->key[q] = p->v[q];
    f->nv = (uint8_t)p->nv;
    f->tex = (uint8_t)p->tex;
    f->tpage = p->tpage; f->clut = p->clut;
    f->col = RGB(p->rgb[0] > 127 ? 255 : p->rgb[0] * 2, p->rgb[1] > 127 ? 255 : p->rgb[1] * 2, p->rgb[2] > 127 ? 255 : p->rgb[2] * 2);
    double zs = 0;
    for (int q = 0; q < p->nv; q++) { f->x[q] = (float)X[q]; f->y[q] = (float)Y[q]; f->u[q] = p->uv[q][0]; f->v[q] = p->uv[q][1]; zs += Z[q]; }
    f->z = (float)(zs / p->nv);
    npolys++;
}
/* smooth light, as the 41: each corner lit by the average facing of the faces that share it */
#define NH 4096
static struct { const int16_t *key; float x, y, z; } nh[NH];
static int nh_slot(const int16_t *key) {
    unsigned h = (unsigned)(((uintptr_t)key >> 1) * 2654435761u) & (NH - 1);
    for (int i = 0; i < NH; i++, h = (h + 1) & (NH - 1))
        if (nh[h].key == key || !nh[h].key) { nh[h].key = key; return (int)h; }
    return -1;
}
static void smooth_light(void) {
    memset(nh, 0, sizeof nh);
    for (int i = 0; i < npolys; i++)
        for (int q = 0; q < polys[i].nv; q++) {
            int h = nh_slot(polys[i].key[q]);
            if (h >= 0) { nh[h].x += polys[i].nx; nh[h].y += polys[i].ny; nh[h].z += polys[i].nz; }
        }
    for (int i = 0; i < npolys; i++)
        for (int q = 0; q < polys[i].nv; q++) {
            int h = nh_slot(polys[i].key[q]);
            if (h < 0) { polys[i].kv[q] = polys[i].k; continue; }
            float x = nh[h].x, y = nh[h].y, z = nh[h].z, l = __builtin_sqrtf(x * x + y * y + z * z);
            if (l <= 0) { polys[i].kv[q] = polys[i].k; continue; }
            float li = (-z * 0.80f - y * 0.45f - x * 0.30f) / l;
            if (li < 0) li = 0;
            float k = 0.62f + 0.50f * li;
            if (k > 1.15f) k = 1.15f;
            polys[i].kv[q] = (uint8_t)(k * 200);
        }
}
static int cmp_z(const void *a, const void *b) { float d = ((const FPoly *)b)->z - ((const FPoly *)a)->z; return d > 0 ? 1 : d < 0 ? -1 : 0; }
/* one textured triangle into fig (affine, like the PS1), the texels lit by k */
static void tri_tex(const FPoly *f, int i0, int i1, int i2, const float *X, const float *Y) {
    float x0 = X[i0], y0 = Y[i0], x1 = X[i1], y1 = Y[i1], x2 = X[i2], y2 = Y[i2];
    float den = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (den > -0.01f && den < 0.01f) return;
    int minx = (int)(x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2)), maxx = (int)(x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2)) + 1;
    int miny = (int)(y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2)), maxy = (int)(y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2)) + 1;
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx > tw - 1) maxx = tw - 1;
    if (maxy > th - 1) maxy = th - 1;
    for (int y = miny; y <= maxy; y++)
        for (int x = minx; x <= maxx; x++) {
            float pxf = x + 0.5f, pyf = y + 0.5f;
            float w1 = ((pxf - x0) * (y2 - y0) - (x2 - x0) * (pyf - y0)) / den;
            float w2 = ((x1 - x0) * (pyf - y0) - (pxf - x0) * (y1 - y0)) / den;
            float w0 = 1 - w1 - w2;
            if (w0 < -0.001f || w1 < -0.001f || w2 < -0.001f) continue;
            int k = (int)(w0 * f->kv[i0] + w1 * f->kv[i1] + w2 * f->kv[i2]);
            uint16_t c;
            if (f->tex) {
                int u = (int)(w0 * f->u[i0] + w1 * f->u[i1] + w2 * f->u[i2]), v = (int)(w0 * f->v[i0] + w1 * f->v[i1] + w2 * f->v[i2]);
                uint16_t t = texel(f->tpage, f->clut, u, v);
                if (!t) continue;
                c = c565(t);
            } else c = f->col;
            int r = ((c >> 11) * k) / 200, g = (((c >> 5) & 63) * k) / 200, b = ((c & 31) * k) / 200;
            if (r > 31) r = 31;
            if (g > 63) g = 63;
            if (b > 31) b = 31;
            uint16_t o = (uint16_t)(r << 11 | g << 5 | b);
            tbuf[y * tw + x] = o ? o : 1;
        }
}
/* draws the entity's model into fig, standing, scaled to fit */
static void render_fig(Entity *e) {
    memset(tbuf, 0, (size_t)(tw * th) * 2);
    vram_now = port_gpu_vram();
    int nb = DIGIMON_DATA[e->type].boneCount;
    if (nb <= 0 || nb > 40 || !vram_now) return;
    PositionData *pd = e->posData;
    MATRIX root;
    GsGetLw(&pd[0].posMatrix, &root);
    /* undo the root's whole rotation (its matrix, transposed): the model in its own frame, whatever way it faces */
    double va = 2.85,   /* its front, turned a little (its front is -z in its own frame) */
           cva = __builtin_cos(va), sva = __builtin_sin(va), pa = fig_pitch, cpa = __builtin_cos(pa), spa = __builtin_sin(pa);
    double R1[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) R1[i][j] = root.m[j][i] / 4096.0;
    double R2[3][3] = { { cva, 0, sva }, { 0, 1, 0 }, { -sva, 0, cva } };
    double R3[3][3] = { { 1, 0, 0 }, { 0, cpa, -spa }, { 0, spa, cpa } };
    double T[3][3], V[3][3];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { T[i][j] = 0; for (int k = 0; k < 3; k++) T[i][j] += R2[i][k] * R1[k][j]; }
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { V[i][j] = 0; for (int k = 0; k < 3; k++) V[i][j] += R3[i][k] * T[k][j]; }
    npolys = 0;
    for (int b = 0; b < nb; b++) {
        GsDOBJ2 *o = &pd[b].obj;
        if (!o->tmd || !o->coord2) continue;
        MATRIX lw;
        GsGetLw(o->coord2, &lw);
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) { double s2 = 0; for (int k = 0; k < 3; k++) s2 += V[i][k] * lw.m[k][j]; vm[i][j] = s2; }
            double s2 = 0;
            for (int k = 0; k < 3; k++) s2 += V[i][k] * (double)(lw.t[k] - root.t[k]);
            vt[i] = s2;
        }
        port_tmd_polys(o->tmd, collect, NULL);
    }
    if (!npolys) return;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (int i = 0; i < npolys; i++)
        for (int k = 0; k < polys[i].nv; k++) {
            if (polys[i].x[k] < minx) minx = polys[i].x[k];
            if (polys[i].x[k] > maxx) maxx = polys[i].x[k];
            if (polys[i].y[k] < miny) miny = polys[i].y[k];
            if (polys[i].y[k] > maxy) maxy = polys[i].y[k];
        }
    float sc = (tw - 2) / (maxx - minx + 1), sc2 = (th - 2) / (maxy - miny + 1);
    if (sc2 < sc) sc = sc2;
    float ox = (tw - (maxx - minx) * sc) / 2, oy = th - 1 - (maxy - miny) * sc;
    smooth_light();
    qsort(polys, (size_t)npolys, sizeof polys[0], cmp_z);
    for (int i = 0; i < npolys; i++) {
        FPoly *f = &polys[i];
        float X[4], Y[4];
        for (int k = 0; k < f->nv; k++) { X[k] = ox + (f->x[k] - minx) * sc; Y[k] = oy + (f->y[k] - miny) * sc; }
        tri_tex(f, 0, 1, 2, X, Y);
        if (f->nv == 4) tri_tex(f, 1, 3, 2, X, Y);
    }
}
/* the picture of the partner at (x, y): made once while it stands still (animation 0), or after 2 s anyway */
static void draw_model(Entity *e, int x, int y) {
    if (!e || !e->posData || e->type < 0 || e->type >= NUM_DIGIMON) return;
    static int fig_map = -1, fig_have;
    if (e->type != fig_type || CURRENT_SCREEN != fig_map) { fig_type = e->type; fig_map = CURRENT_SCREEN; fig_ready = 0; fig_wait = 0; }
    if (!fig_ready) {
        /* wait a second on the map first (just after loading, the bones are not in place yet), then take it standing
         * still (animation 0), or after 3 seconds anyway; the old picture stays meanwhile */
        if (GAME_STATE == 0 && e->isOnMap) fig_wait++;
        if (fig_wait > 6 && (e->anim.animId == 0 || fig_wait > 18)) { render_fig(e); fig_ready = 1; fig_have = 1; }
        else if (!fig_have) return;
    }
    for (int j = 0; j < FH; j++)
        for (int i = 0; i < FW; i++) { uint16_t c = fig[j * FW + i]; if (c) px(x + i, y + j, c); }
}
static void fig_refresh(void) { fig_ready = 0; fig_wait = 0; }
/* a small picture with an outline around its shape, as on the 41's map: a dark ring (it stands out on any floor) and,
 * for the Digimon that fight, a light blue ring inside it */
static void outlined2(const uint16_t *img, int w, int h, int x0, int y0, int ring) {
    static uint8_t m[40 * 40];   /* 0 empty, 1 picture, 2 first ring, 3 second ring */
    int W2 = w + 4, H2 = h + 4;
    if (W2 > 40 || H2 > 40) return;
    memset(m, 0, sizeof m);
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) if (img[j * w + i]) m[(j + 2) * 40 + i + 2] = 1;
    for (int pass = 2; pass <= 3; pass++)
        for (int j = 0; j < H2; j++)
            for (int i = 0; i < W2; i++) {
                if (m[j * 40 + i]) continue;
                for (int d = 0; d < 4; d++) {
                    int a2 = i + (d == 0) - (d == 1), b2 = j + (d == 2) - (d == 3);
                    if (a2 >= 0 && b2 >= 0 && a2 < W2 && b2 < H2 && m[b2 * 40 + a2] && m[b2 * 40 + a2] < pass) { m[j * 40 + i] = (uint8_t)pass; break; }
                }
            }
    for (int j = 0; j < H2; j++)
        for (int i = 0; i < W2; i++) {
            uint8_t k = m[j * 40 + i];
            int x = x0 - 2 + i, y = y0 - 2 + j;
            if (k == 1) px(x, y, img[(j - 2) * w + i - 2]);
            else if (k == 2) px(x, y, ring == 1 ? RGB(70, 220, 240) : ring == 2 ? RGB(80, 220, 100) : RGB(16, 16, 20));
            else if (k == 3 && ring) px(x, y, RGB(16, 16, 20));
        }
}
static void outlined(const uint16_t *img, int w, int h, int x0, int y0) { outlined2(img, w, h, x0, y0, 0); }
/* a 16x16 sprite of the game's images (4 bits) into a small picture */
static void sprite16(uint16_t *pic, int tpx, int tpy, int u, int v, int cx, int cy) {
    const uint16_t *clut = &pv[cy * 1024 + cx];
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++) {
            int su = u + i, sv = tpy + v + j;
            uint16_t t = pv[(sv & 511) * 1024 + ((tpx + (su >> 2)) & 1023)], c = clut[(t >> ((su & 3) * 4)) & 15];
            pic[j * 16 + i] = c ? (c565(c) ? c565(c) : 1) : 0;
        }
}
/* a Digimon without a portrait in the evolution sheet (the map's own ones): a tiny picture of its model, made once
 * per Digimon kind while on the map (its texture is in the VRAM then) */
#define IC 26
static uint16_t icons[8][IC * IC];
static int icon_type[8] = { -1, -1, -1, -1, -1, -1, -1, -1 }, icon_map[8], icon_next;
static void model_icon(Entity *e, int cx, int cy) {
    int k;
    for (k = 0; k < 8; k++) if (icon_type[k] == e->type && icon_map[k] == CURRENT_SCREEN) break;
    if (k == 8) {
        k = icon_next; icon_next = (icon_next + 1) & 7;
        tbuf = icons[k]; tw = th = IC; fig_pitch = 0.75;   /* seen more from above, like the map */
        render_fig(e);
        tbuf = fig; tw = FW; th = FH; fig_pitch = 0.20;
        icon_type[k] = e->type; icon_map[k] = CURRENT_SCREEN;
    }
    outlined(icons[k], IC, IC, cx - IC / 2, cy - IC / 2);
}

/* ================= game data helpers ================= */
static int partner_ok(void) {
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    return d->entity.type >= 0 && d->entity.type < NUM_DIGIMON && d->stats.base.hp > 0;
}
static const char *const LEVEL_NAMES[6] = { "-", "Bebé", "Niño", "Novato", "Campeón", "Definitivo" };
/* the technique of an animation slot of the partner's species (DIGIMON_DATA.moves), or -1 */
static int species_move(int type, int k) {
    int id = DIGIMON_DATA[type].moves[k];
    return id == 0xff ? -1 : id;
}
static int finisher_of(int type) {
    for (int k = 15; k >= 0; k--) { int id = species_move(type, k); if (id >= 0x3a && id < 0x79) return id; }
    return -1;
}
static int equipped_move(int slot) {   /* technique id in that slot, or -1 */
    uint8_t a = PARTNER_ENTITY.digimonEntity.stats.base.moves[slot];
    if (a == 0xff || a < 0x2e || a >= 0x2e + 16) return -1;
    return species_move(PARTNER_ENTITY.digimonEntity.entity.type, a - 0x2e);
}

/* ================= tabs ================= */
enum { T_DATOS, T_TECNICAS, T_EVO, T_MAPA, T_INFO, NTABS };
static const char *const TAB_NAMES[NTABS] = { "Datos", "Técnicas", "Evolución", "Mapa", "i" };
static const int TAB_X[NTABS + 1] = { 2, 64, 140, 220, 286, 318 };
static int tab;
static const char *msg;           /* a short note at the bottom (Técnicas) */
static uint32_t msg_until;

static void draw_tabs(void) {
    for (int i = 0; i < NTABS; i++) {
        int x = TAB_X[i], w = TAB_X[i + 1] - TAB_X[i] - 2;
        if (i == tab) box_lit(x, 1, w, 22); else box(x, 1, w, 22);
        text_c(x + w / 2, 6, TAB_NAMES[i], i == tab ? C_YELLOW : RGB(170, 180, 192));
    }
}

/* ---- Datos: the game's Digimon status screen (renderDigimonStatsView), rearranged for this screen ---- */
/* happiness and discipline, as the game draws them (game_menu.c): a pink bar (0..50) that, once full, gets a blue
 * one (0..50) over it; 50 game pixels are 40 here */
static void mood_bar(int x, int y, int upper, int v) {
    frame_bar(x, y - 1, 40, 8);
    y += 0;
    if (v < 0) v = 0;
    if (v > 50) v = 50;
    if (upper) {
        spr(512, 256, 0x4a, 0xf0, 40, 6, 112, 501, x, y);
        if (v) spr(512, 256, 0x18, 0xf0, v * 40 / 50, 6, 112, 502, x, y);
    } else {
        if (v) spr(512, 256, 0x4a, 0xf0, v * 40 / 50, 6, 112, 501, x, y);
    }
}
static void label_val(int x, int y, const char *label, int bx, int bw, int v) {
    text(x, y, label, C_TEXT);
    inset(bx, y - 2, bw, 14);
    num_r(bx + bw - 3, y, v, C_TEXT);
}
static void tab_data(void) {
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    int type = d->entity.type;
    box(2, 25, 316, 213);
    if (!partner_ok()) { text(12, 34, "Todavía no hay compañero.", C_GREY); return; }
    /* PERFIL */
    sys(0, 0x4b + 0x80, 0x35, 0x0b, 8, 8, 30);
    text(8, 45, "Nombre", C_TEXT); inset(64, 43, 110, 14); text_sjis(68, 45, PARTNER_ENTITY.name, C_TEXT);
    text(8, 62, "Digimon", C_TEXT); inset(64, 60, 110, 14); text_sjis(68, 62, DIGIMON_NAME(type), C_YELLOW);
    text(182, 30, "Activo", C_TEXT); inset(230, 28, 84, 14);
    { char s[24] = ""; cat_num(s, PARTNER_PARA.wakeupHour); strcat(s, "-"); cat_num(s, PARTNER_PARA.sleepyHour); text(236, 30, s, C_TEXT); }
    text(182, 46, "Tipo", C_TEXT); inset(230, 44, 84, 14);
    {   /* the attribute, then the specialities (fire, battle...), as the 41 */
        int k = 233;
        if (DIGIMON_DATA[type].type) { sys((DIGIMON_DATA[type].type - 1) * 0xc, 0x80, 0xc, 0xc, 0, k, 45); k += 14; }
        for (int i = 0; i < 3; i++) {
            int sp = DIGIMON_DATA[type].special[i];
            if (sp == 0xff) continue;
            int row = (sp == 2 || sp == 3 || sp == 4) ? 1 : sp == 5 ? 2 : 0;
            int frame = PLAYTIME_FRAMES % 10 < 5 ? 0 : 0xc;
            sys(frame + sp * 0x18 + 0x24, 0x80, 0xc, 0xc, row, k, 45);
            k += 14;
        }
    }
    text(182, 62, "Nivel", C_TEXT); inset(230, 60, 84, 14);
    text(236, 62, LEVEL_NAMES[DIGIMON_DATA[type].level < 6 ? DIGIMON_DATA[type].level : 0], C_TEXT);
    label_val(8, 80, "Edad", 42, 28, PARTNER_PARA.age);
    label_val(78, 80, "Peso", 112, 34, PARTNER_PARA.weight);
    label_val(154, 80, "Errores", 210, 26, PARTNER_PARA.careMistakes);
    label_val(244, 80, "Bat.", 276, 38, PARTNER_PARA.battles);
    sepline(6, 97, 308);
    vline(177, 101, 134, C_EDGE2); vline(178, 101, 134, C_EDGE); vline(179, 101, 134, C_EDGE2);

    /* CONDICIÓN */
    sys(0, 0x56 + 0x80, 0x35, 0x0b, 8, 8, 103);
    draw_model(&d->entity, 60, 100);   /* as in the 41: big, below the line, behind the rows */
    for (int i = 0; i < 3; i++) {   /* lives: hearts */
        sys(0xf4, 0x8c, 0xc, 0xb, 6, 128 + i * 14, 103);
        if (i < PARTNER_ENTITY.lives) sys(0xe8, 0x8c, 0xc, 0xb, 6, 128 + i * 14, 103);
    }
    {   /* the conditions: the game's icons; "Bien" when there are none */
        static const uint32_t mask[6] = { 0x40, 0x20, 0x04, 0x01, 0x10, 0x02 };
        static const char *const name[6] = { "Enfermo", "Herido", "Hambre", "Sueño", "Triste", "Cansado" };
        uint32_t c = PARTNER_PARA.condition;
        int y = 118, any = 0;
        for (int i = 0; i < 6 && y < 150; i++)
            if (c & mask[i]) {
                int row = (i == 0 || i == 4) ? 2 : i == 5 ? 1 : 0;
                sys(i * 0xc + 0x30, 0x8c, 0xc, 0xc, row, 8, y);
                text(22, y, name[i], C_YELLOW);
                y += 13; any = 1;
            }
        if (c & 8) { sys(0x60, 0xc8, 0xc, 0xc, 0, 8, y); text(22, y, "Baño", C_YELLOW); any = 1; }
        if (!any) { sys(0, 0xf4, 0xb, 0xb, 10, 8, 118); text(22, 118, "Bien", RGB(150, 240, 120)); }
    }
    /* happiness, discipline, tiredness, virus: icon, bar and number */
    {
        int y = 158;
        sys(5 * 0xc + 0x30, 0x8c, 0xc, 0xc, 1, 8, y);
        text(22, y, "Cansancio", C_TEXT);
        frame_bar(100, y + 2, 40, 7); rect(100, y + 2, PARTNER_PARA.tiredness * 40 / 100 > 40 ? 40 : PARTNER_PARA.tiredness * 40 / 100, 7, C_TEAL);
        inset(144, y - 2, 30, 14); num_r(171, y, PARTNER_PARA.tiredness, C_TEXT);
        y += 16;
        sys(PARTNER_PARA.happiness >= 0 ? 0 : 0xb, 0xf4, 0xb, 0xb, 10, 8, y);
        text(22, y, "Felicidad", C_TEXT);
        mood_bar(100, y + 3, PARTNER_PARA.happiness >= 0, PARTNER_PARA.happiness >= 0 ? PARTNER_PARA.happiness / 2 : (PARTNER_PARA.happiness + 100) / 2);
        inset(144, y - 2, 30, 14); num_r(171, y, PARTNER_PARA.happiness, C_TEXT);
        y += 16;
        sys(PARTNER_PARA.discipline >= 50 ? 0x16 : 0x21, 0xf4, 0xb, 0xb, 10, 8, y);
        text(22, y, "Disciplina", C_TEXT);
        mood_bar(100, y + 3, PARTNER_PARA.discipline >= 50, PARTNER_PARA.discipline >= 50 ? PARTNER_PARA.discipline - 50 : PARTNER_PARA.discipline);
        inset(144, y - 2, 30, 14); num_r(171, y, PARTNER_PARA.discipline, C_TEXT);
        y += 16;
        sys(0x2c, 0x74 + 0x80, 9, 0xb, 10, 9, y);
        text(22, y, "Virus", C_TEXT);
        frame_bar(100, y + 2, 40, 7); { int w = PARTNER_PARA.virusBar * 4; if (w > 40) w = 40; rect(100, y + 2, w, 7, C_VIRUS); }
        inset(144, y - 2, 30, 14); num_r(171, y, PARTNER_PARA.virusBar, C_TEXT);
        y += 18;
        label_val(8, y, "Vida", 42, 40, PARTNER_PARA.remainingLifetime);
        label_val(92, y, "Evo", 120, 54, PARTNER_PARA.evoTimer);
    }

    /* PARÁMETROS */
    sys(0, 0x61 + 0x80, 0x35, 0x0b, 8, 184, 103);
    {
        static const char *const lab[6] = { "PV", "PM", "Ataque", "Defensa", "Veloc.", "Cerebro" };
        int val[6] = { d->stats.base.hp, d->stats.base.mp, d->stats.base.off, d->stats.base.def, d->stats.base.speed, d->stats.base.brain };
        int max[6] = { 9999, 9999, 999, 999, 999, 999 };
        for (int i = 0; i < 6; i++) {
            int y = 118 + i * 19;
            sys(0x93 + i * 0xb, 0x3a + 0x80, i == 5 ? 0xa : 0xb, 0xb, 0xb, 184, y);
            text(198, y, lab[i], C_YELLOW);
            if (i < 2) {
                char s[24] = "";
                cat_num(s, i == 0 ? d->stats.current.currentHP : d->stats.current.currentMP); strcat(s, "/"); cat_num(s, val[i]);
                text_r(312, y, s, C_TEXT);
            } else num_r(312, y, val[i], C_TEXT);
            frame_bar(198, y + 12, 114, 3);
            rect(198, y + 12, val[i] * 114 / max[i] > 114 ? 114 : val[i] * 114 / max[i], 3, C_TEAL);
        }
    }
}

/* ---- Técnicas: the three slots, the species' techniques (touch a slot, then a technique) ---- */
static int sel_slot = -1;
static int tech_list[16], ntech;
static void build_tech_list(int type) {
    ntech = 0;
    for (int k = 0; k < 16; k++) {
        int id = species_move(type, k);
        if (id < 0 || id >= 0x3a) continue;   /* the finisher apart */
        int dup = 0;
        for (int j = 0; j < ntech; j++) if (tech_list[j] == k) dup = 1;
        if (!dup) tech_list[ntech++] = k;
    }
}
#define TECH_Y0 84
#define TECH_DY 15
static void tab_moves(void) {
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    box(2, 25, 316, 213);
    if (!partner_ok()) { text(12, 34, "Todavía no hay compañero.", C_GREY); return; }
    int type = d->entity.type;
    for (int s = 0; s < 3; s++) {
        int x = 6 + s * 104;
        if (s == sel_slot) box_lit(x, 29, 100, 20); else box(x, 29, 100, 20);
        int id = equipped_move(s);
        if (id < 0) text_c(x + 50, 34, "- - -", C_GREY);
        else text_sjis_max(x + 6, 34, MOVE_NAMES[id], C_TEXT, 90);
    }
    int fin = finisher_of(type);
    btl(0, 0x9d, 48, 15, 492, 10, 55);
    if (fin >= 0) text_sjis(66, 57, MOVE_NAMES[fin], C_YELLOW);
    sepline(6, 75, 308);
    build_tech_list(type);
    for (int i = 0; i < ntech; i++) {
        int id = species_move(type, tech_list[i]);
        int col = i % 2, row = i / 2;
        int x = 8 + col * 154, y = TECH_Y0 + row * TECH_DY;
        int learned = hasMove(id) == 1, eq = 0;
        for (int s = 0; s < 3; s++) if (equipped_move(s) == id) eq = 1;
        if (eq) blend(x - 2, y - 2, 150, 14, RGB(60, 110, 160), 110);
        if (eq) sys(137, 0x8c, 10, 10, 0, x - 1, y);   /* the game's arrow */
        text_sjis_max(x + 11, y, MOVE_NAMES[id], learned ? C_TEXT : C_DIM, 104);
        if (learned) num_r(x + 146, y, MOVE_DATA[id].power, C_TEXT);
        else num_r(x + 146, y, MOVE_DATA[id].power, C_DIM);
    }
    box(6, 214, 308, 20);
    const char *m = msg && (int32_t)(port_vsync_count - msg_until) < 0 ? msg : GAME_STATE != 0 ? "Fuera de combate" : sel_slot < 0 ? "Tocá una técnica: la pone o la saca" : "Ahora tocá una técnica";
    text_c(160, 218, m, C_GREY);
}
static void note(const char *m) { msg = m; msg_until = port_vsync_count + 150; }
static void moves_touch(int x, int y) {
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    if (!partner_ok() || GAME_STATE != 0) return;
    int type = d->entity.type;
    if (y >= 29 && y < 49) {
        int s = (x - 6) / 104;
        if (s < 0 || s > 2) return;
        if (sel_slot == s) {   /* the same slot again: empty it (one attack must stay) */
            int id = equipped_move(s), others = 0;
            for (int k = 0; k < 3; k++) if (k != s && equipped_move(k) >= 0 && MOVE_DATA[equipped_move(k)].power > 0) others = 1;
            if (id >= 0 && !others) { note("Tiene que quedar una de ataque"); playSound(0, 4); return; }
            d->stats.base.moves[s] = 0xff; EQUIPPED_MOVES[s] = 0xff; sel_slot = -1; playSound(0, 3);
            return;
        }
        sel_slot = s; playSound(0, 2);
        return;
    }
    if (y >= TECH_Y0 - 2 && y < TECH_Y0 + 8 * TECH_DY) {
        build_tech_list(type);
        int i = ((y - TECH_Y0 + 2) / TECH_DY) * 2 + (x >= 162);
        if (i < 0 || i >= ntech) return;
        int k = tech_list[i], id = species_move(type, k);
        int at = -1;
        for (int q = 0; q < 3; q++) if (equipped_move(q) == id) at = q;
        if (at >= 0 && sel_slot < 0) {   /* an equipped one: it comes off (an attack must stay) */
            int others = 0;
            for (int q = 0; q < 3; q++) if (q != at && equipped_move(q) >= 0 && MOVE_DATA[equipped_move(q)].power > 0) others = 1;
            if (!others) { note("Tiene que quedar una de ataque"); playSound(0, 4); return; }
            d->stats.base.moves[at] = 0xff; EQUIPPED_MOVES[at] = 0xff;
            playSound(0, 3);
            return;
        }
        if (hasMove(id) != 1) { note("Todavía no la aprendió"); playSound(0, 4); return; }
        int slot = sel_slot;
        if (slot < 0) for (int q = 0; q < 3 && slot < 0; q++) if (equipped_move(q) < 0) slot = q;   /* the first free slot */
        if (slot < 0) { note("No hay lugar: sacá una primero"); playSound(0, 4); return; }
        int old = equipped_move(slot);
        for (int q = 0; q < 3; q++)   /* already in another slot: they swap */
            if (q != slot && equipped_move(q) == id) { d->stats.base.moves[q] = d->stats.base.moves[slot]; EQUIPPED_MOVES[q] = old < 0 ? 0xff : (uint8_t)old; }
        if (MOVE_DATA[id].power <= 0) {   /* a support technique cannot leave the slots without an attack */
            int att = 0;
            for (int q = 0; q < 3; q++) if (q != slot && equipped_move(q) >= 0 && MOVE_DATA[equipped_move(q)].power > 0) att = 1;
            if (!att) { note("Tiene que quedar una de ataque"); playSound(0, 4); return; }
        }
        d->stats.base.moves[slot] = (uint8_t)(k + 0x2e);
        EQUIPPED_MOVES[slot] = (uint8_t)id;
        sel_slot = -1;
        playSound(0, 3);
    }
}

/* ---- Evolución: the game's evolution sheet for the partner (renderEvoChartDetail): where it came from on the left,
 * what it can become on the right; touch one of the right to see what it asks (calculateRequirementScore) ---- */
typedef struct { int16_t posX, posY; uint8_t u, v, clut, pad; } PEvoBox;
typedef struct { int16_t x1, x2, x3, x4, y1, y2, y3, y4; } PLine4;
typedef struct { int16_t posX, posY, unk4, unk6; } PChartSprite;
typedef struct { uint8_t r, g, b; } PRGB8;
typedef struct { int8_t from[5]; int8_t to[6]; } PEvoPath;
typedef struct { int16_t digimon, hp, mp, offense, defense, speed, brain, care, weight, discipline, happiness, battles, techs; int8_t flags; uint8_t padding; } PEvoReq;
extern PEvoBox EVO_CHART_BOXES[];
extern PLine4 CHART_FROM_LINES_EVEN[], CHART_FROM_LINES_ODD[], CHART_TO_LINES_EVEN[], CHART_TO_LINES_ODD[];
extern PChartSprite CHART_FROM_SPRITES_EVEN[], CHART_FROM_SPRITES_ODD[], CHART_TO_SPRITES_EVEN[], CHART_TO_SPRITES_ODD[];
extern PRGB8 MAIN_D_80124A84[];
extern PEvoPath EVOLUTION_PATHS[];
extern PEvoReq EVOLUTION_REQS[];
int32_t hasDigimonRaised(int32_t digimonId);
int8_t getNumMasteredMoves(void);

#define EVX(gx) (160 + (gx) * 27 / 25)
#define EVY(gy) (146 + (gy) * 5 / 4)
#define PS 26   /* portrait size here (16 in the game) */
static int evo_sel = -1;           /* the target whose requirements are shown */
static int evo_hit[11][3];         /* id, x, y of each portrait drawn (for touches) */
static int evo_nhit;

static void line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0, sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;) {
        px(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}
static void chart_line(const PLine4 *l, uint16_t c, uint16_t edge) {
    for (int o = -1; o <= 1; o++) {
        uint16_t col = o ? edge : c;
        line(EVX(l->x1), EVY(l->y1) + o, EVX(l->x2), EVY(l->y2) + o, col);
        line(EVX(l->x2), EVY(l->y2) + o, EVX(l->x3), EVY(l->y3) + o, col);
        line(EVX(l->x3), EVY(l->y3) + o, EVX(l->x4), EVY(l->y4) + o, col);
    }
}
static uint16_t rgb8(const PRGB8 *c) { return RGB(c->r, c->g, c->b); }
/* a portrait of the sheet (16x16 at 512,256 with its colours at 112, 488 + n), 20x20 here, in the game's grey frame */
static int sheet_frame(void) { return (port_vsync_count / 20) & 1 ? 0x10 : 0; }   /* the sheet's 2nd picture: u + 16 */
static void portrait(int id, int x, int y) {
    rect(x - 2, y - 2, PS + 4, PS + 4, RGB(60, 60, 60));
    rect(x - 1, y - 1, PS + 2, PS + 2, RGB(135, 135, 135));
    hline(x - 2, y - 2, PS + 4, RGB(190, 190, 190)); vline(x - 2, y - 2, PS + 4, RGB(190, 190, 190));
    if (id <= 0 || id > 62) return;
    const PEvoBox *b = &EVO_CHART_BOXES[id - 1];
    if (hasDigimonRaised(id) == 1) spr_s(512, 256, 0, b->u + sheet_frame(), b->v, 16, 16, 112, 488 + b->clut, x, y, PS, PS);
    else spr_sil(512, 256, b->u + sheet_frame(), b->v, 16, 16, 112, 488 + b->clut, x, y, PS, PS, RGB(40, 40, 44));   /* not raised yet: its shadow */
}
/* a column of the game's evolution sheet: its colour with a light and a dark edge */
static void column(int x, int y, int w, int h, uint16_t fill, uint16_t lite, uint16_t dark) {
    rect(x, y, w, h, fill);
    hline(x, y, w, lite); vline(x, y, h, lite);
    hline(x, y + h - 1, w, dark); vline(x + w - 1, y, h, dark);
}
/* calculateRequirementScore (evolution.c), shown: four parts, three are enough */
static void req_icon(int ok, int x, int y) { sys(ok ? 0 : 0xb, 0xf4, 0xb, 0xb, 10, x, y); }
static void evo_requirements(int cur, int t) {
    const PEvoReq *r = &EVOLUTION_REQS[t];
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    uint16_t OK = RGB(150, 240, 120), NO = RGB(240, 90, 80);
    popup(4, 27, 208, 211);
    if (hasDigimonRaised(t) == 1) text_sjis_max(10, 33, DIGIMON_NAME(t), C_YELLOW, 150); else text(10, 33, "? ? ?", C_YELLOW);
    if (DIGIMON_DATA[cur].level <= 1) { text(10, 56, "Evoluciona con el tiempo", C_TEXT); return; }
    if (r->care == -1 && r->weight == -1 && r->digimon == -1) { text(10, 56, "Por un camino especial", C_TEXT); return; }
    char s[64];
    int maxcm = (r->flags & 0x10) != 0, maxbat = r->flags & 1;
    static char *const SN[6] = { "PV", "PM", "Ataque", "Defensa", "Veloc.", "Cerebro" };
    int st[6] = { d->stats.base.hp / 10, d->stats.base.mp / 10, d->stats.base.off, d->stats.base.def, d->stats.base.speed, d->stats.base.brain };
    int rq[6] = { r->hp, r->mp, r->offense, r->defense, r->speed, r->brain };
    /* the four parts */
    int ok_att, ok_w, ok_cm, ok_x = 0, nm = getNumMasteredMoves();
    if (DIGIMON_DATA[t].level == 3) {
        int hi = 0;
        for (int i = 0; i < 6; i++) { int top = 1; for (int j = 0; j < 6; j++) if (st[i] < st[j]) top = 0; if (top) hi = i; }
        ok_att = rq[hi] == 1;
    } else { ok_att = 1; for (int i = 0; i < 6; i++) if (rq[i] != -1 && st[i] < rq[i]) ok_att = 0; }
    ok_w = r->weight - 5 <= PARTNER_PARA.weight && PARTNER_PARA.weight <= r->weight + 5;
    ok_cm = maxcm ? PARTNER_PARA.careMistakes <= r->care : PARTNER_PARA.careMistakes >= r->care;
    if (r->digimon != -1 && cur == r->digimon) ok_x = 1;
    if (r->discipline != -1 && PARTNER_PARA.discipline >= r->discipline) ok_x = 1;
    if (r->happiness != -1 && PARTNER_PARA.happiness >= r->happiness) ok_x = 1;
    if (r->battles != -1 && (maxbat ? PARTNER_PARA.battles <= r->battles : PARTNER_PARA.battles >= r->battles)) ok_x = 1;
    if (r->techs != -1 && nm >= r->techs) ok_x = 1;
    strcpy(s, ""); cat_num(s, ok_att + ok_w + ok_cm + ok_x); strcat(s, "/4");
    text_r(206, 33, s, ok_att + ok_w + ok_cm + ok_x >= 3 ? OK : C_TEXT);
    int y = 50;
    req_icon(ok_att, 8, y); text(22, y, "Atributos", C_TEXT); y += 15;
    if (DIGIMON_DATA[t].level == 3) {
        int col = 0;
        text(18, y, "El mayor:", C_GREY); y += 14;
        for (int i = 0; i < 6; i++) if (rq[i] == 1) { text(18 + col * 94, y, SN[i], ok_att ? OK : NO); if (++col == 2) { col = 0; y += 14; } }
        if (col) y += 14;
    } else {
        int col = 0;
        for (int i = 0; i < 6; i++) {
            if (rq[i] == -1) continue;
            int x = 18 + col * 94;
            text(x, y, SN[i], st[i] >= rq[i] ? OK : NO);
            num_r(x + 88, y, i < 2 ? rq[i] * 10 : rq[i], C_TEXT);
            if (++col == 2) { col = 0; y += 14; }
        }
        if (col) y += 14;
    }
    y += 2;
    req_icon(ok_w, 8, y); strcpy(s, "Peso "); cat_num(s, r->weight - 5); strcat(s, "-"); cat_num(s, r->weight + 5); strcat(s, " ("); cat_num(s, PARTNER_PARA.weight); strcat(s, ")"); text(22, y, s, C_TEXT); y += 16;
    req_icon(ok_cm, 8, y); strcpy(s, maxcm ? "Errores máx " : "Errores mín "); cat_num(s, r->care); strcat(s, " ("); cat_num(s, PARTNER_PARA.careMistakes); strcat(s, ")"); text(22, y, s, C_TEXT); y += 16;
    req_icon(ok_x, 8, y); text(22, y, "Extra (alcanza una)", C_TEXT); y += 15;
#define XLINE(cond, lab, val) do { text(18, y, lab, (cond) ? OK : C_TEXT); if ((val) >= 0) num_r(206, y, val, C_TEXT); y += 14; } while (0)
    if (r->digimon != -1) { int c = cur == r->digimon; int x = text(18, y, "Si es ", c ? OK : C_TEXT); text_sjis_max(x, y, DIGIMON_NAME(r->digimon), c ? OK : C_TEXT, 200 - x); y += 14; }
    if (r->discipline != -1) XLINE(PARTNER_PARA.discipline >= r->discipline, "Disciplina", r->discipline);
    if (r->happiness != -1) XLINE(PARTNER_PARA.happiness >= r->happiness, "Felicidad", r->happiness);
    if (r->battles != -1) XLINE(maxbat ? PARTNER_PARA.battles <= r->battles : PARTNER_PARA.battles >= r->battles, maxbat ? "Batallas máx" : "Batallas", r->battles);
    if (r->techs != -1) XLINE(nm >= r->techs, "Técnicas", r->techs);
#undef XLINE
    text(10, 222, "Con 3 de 4 evoluciona", C_GREY);
}
static void tab_evo(void) {
    box(2, 25, 316, 213);
    if (!partner_ok()) { text(12, 34, "Todavía no hay compañero.", C_GREY); return; }
    int cur = PARTNER_ENTITY.digimonEntity.entity.type;
    evo_nhit = 0;
    if (cur < 1 || cur > 62) { text(12, 34, "Sin línea de evolución.", C_GREY); return; }
    const PEvoPath *pth = &EVOLUTION_PATHS[cur - 1];
    int nf = 0, nt = 0;
    for (int i = 0; i < 5; i++) if (pth->from[i] != -1) nf++;
    for (int i = 0; i < 6; i++) if (pth->to[i] != -1) nt++;
    const PLine4 *fl = nf % 2 == 0 ? CHART_FROM_LINES_EVEN : CHART_FROM_LINES_ODD, *tl = nt % 2 == 0 ? CHART_TO_LINES_EVEN : CHART_TO_LINES_ODD;
    const PChartSprite *fs = nf % 2 == 0 ? CHART_FROM_SPRITES_EVEN : CHART_FROM_SPRITES_ODD, *ts = nt % 2 == 0 ? CHART_TO_SPRITES_EVEN : CHART_TO_SPRITES_ODD;
    int fc = nf % 2 == 0 ? 4 : 5, tc = nt % 2 == 0 ? 6 : 5;
    text_c(160, 30, "Línea evo.", C_YELLOW);
    hline(118, 44, 84, C_EDGE);
    column(12, 54, 68, 150, RGB(165, 90, 115), RGB(200, 160, 200), RGB(90, 60, 70));     /* where it came from */
    column(116, 100, 62, 64, RGB(110, 45, 90), RGB(165, 120, 160), RGB(70, 20, 75));    /* now */
    column(216, 40, 98, 194, RGB(130, 80, 15), RGB(200, 140, 80), RGB(95, 55, 10));     /* what it can become */
    for (int j = 0; j < fc; j++) if (pth->from[j] > 0) chart_line(&fl[j], RGB(0xe3, 0x94, 0x07), RGB(0xdb, 0x65, 0x00));
    for (int j = 0; j < tc; j++) if (pth->to[j] > 0) chart_line(&tl[j], rgb8(&MAIN_D_80124A84[j * 2]), rgb8(&MAIN_D_80124A84[j * 2 + 1]));
    for (int j = 0; j < fc; j++) {
        int id = pth->from[j];
        if (id <= 0) continue;
        portrait(id, EVX(fs[j].posX), EVY(fs[j].posY));
    }
    for (int j = 0; j < tc; j++) {
        int id = pth->to[j];
        if (id <= 0) continue;
        int x = EVX(ts[j].posX), y = EVY(ts[j].posY);
        portrait(id, x, y);
        if (evo_nhit < 11) { evo_hit[evo_nhit][0] = id; evo_hit[evo_nhit][1] = x; evo_hit[evo_nhit][2] = y; evo_nhit++; }
    }
    for (int i = 0; i < evo_nhit; i++)   /* the one touched: a yellow frame */
        if (evo_hit[i][0] == evo_sel) {
            int x = evo_hit[i][1], y = evo_hit[i][2];
            for (int t = 3; t <= 4; t++) { hline(x - t, y - t, PS + 2 * t, C_YELLOW); hline(x - t, y + PS - 1 + t, PS + 2 * t, C_YELLOW); vline(x - t, y - t, PS + 2 * t, C_YELLOW); vline(x + PS - 1 + t, y - t, PS + 2 * t, C_YELLOW); }
        }
    /* the partner, in the middle */
    {
        const PEvoBox *b = &EVO_CHART_BOXES[cur - 1];
        int x = 131, y = 116;
        rect(x - 2, y - 2, 36, 36, RGB(60, 60, 60)); rect(x - 1, y - 1, 34, 34, RGB(135, 135, 135));
        spr_s(512, 256, 0, b->u + sheet_frame(), b->v, 16, 16, 112, 488 + b->clut, x, y, 32, 32);
    }
    text(16, 210, LEVEL_NAMES[DIGIMON_DATA[cur].level < 6 ? DIGIMON_DATA[cur].level : 0], C_TEXT);
    hline(14, 223, 70, C_EDGE);
    text_sjis_max(16, 225, DIGIMON_NAME(cur), C_TEXT, 196);
    if (!nt) text_c(265, 130, "Final", C_TEXT);

    /* the requirements of the one touched: a panel on the left, the column on the right stays in sight */
    if (evo_sel > 0) evo_requirements(cur, evo_sel);
}

static void evo_touch(int x, int y) {
    for (int i = 0; i < evo_nhit; i++)
        if (x >= evo_hit[i][1] - 4 && x < evo_hit[i][1] + PS + 4 && y >= evo_hit[i][2] - 4 && y < evo_hit[i][2] + PS + 4) {
            evo_sel = evo_sel == evo_hit[i][0] ? -1 : evo_hit[i][0];
            playSound(0, 2);
            return;
        }
    evo_sel = -1;
}

/* ---- Mapa: the map's walkable tiles (MAP_COLLISION_DATA, 100x100 tiles of 100 units; bit 0x80 = wall) with the
 * tamer, the partner, the other Digimon, the poop and the exits (triggers 110..119, MAP_WARPS). Touch a Digimon or an
 * exit to see what it is ---- */
typedef struct { int16_t spawnX[10], spawnY[10], spawnZ[10], rotation[10], targetMap[10], targetExit[10]; } PMapWarps;
typedef struct { char filename[10]; int8_t num8bppImages, num4bppImages, flags, doorsId, toiletId, loadingName; } PMapEntry;
typedef struct { uint8_t map, x, y; int8_t size; } PPoop;
extern uint8_t MAP_COLLISION_DATA[];
extern PMapWarps MAP_WARPS;
extern PMapEntry MAP_ENTRIES[];
extern char *MAP_NAME_PTR[];
extern uint8_t CURRENT_SCREEN;
extern PPoop WORLD_POOP[];
extern NPCEntity NPC_ENTITIES[8];
typedef struct { int16_t vx, vy, vz, pad; int32_t type; int16_t tileX, tileY; } PDroppedItem;
extern PDroppedItem DROPPED_ITEMS[11];
extern uint8_t ITEM_CLUT_DATA[128];

static int mp_x0, mp_y0, mp_t, mp_ox, mp_oy;   /* tiles shown: first tile, tile size x16, origin on screen */
static int map_sel = 0;                         /* 0 none; 1..10 exit; 100+entity */
static int map_hits[24][3], map_nhit;          /* what, x, y */

static int map_name_ok(int m) { return m >= 0 && m < 256 && MAP_ENTRIES[m].loadingName >= 0 && MAP_ENTRIES[m].loadingName < 70 && MAP_NAME_PTR[MAP_ENTRIES[m].loadingName]; }
static void world_tile(int vx, int vz, int *tx, int *tz) {
    *tx = vx / 100 + 50 - (vx < 0);
    *tz = 50 - vz / 100 - (vz > 0);
}
static int TX(int t16) { return mp_ox + (t16 - mp_x0 * 16) * mp_t / 256; }   /* t16: tile x16 */
static int TY(int t16) { return mp_oy + (t16 - mp_y0 * 16) * mp_t / 256; }
static int atoi_(const char *p) { int v = 0; while (p && *p >= 48 && *p <= 57) v = v * 10 + *p++ - 48; return v; }
/* ---- what the map's script allows now ----
 * A path into a building that is not built yet, an entrance that opens later, a Digimon whose event has not come:
 * the map's script decides them with the story flags (triggers) and values (pstats). Their sections are read here
 * WITHOUT running them: from the start of a section the conditions (IF, SWITCH) are worked out with the flags of
 * now, and the paths are followed (both choices of a question) until a change of map (WARP_TO / TELEPORT) or
 * anything that does something. The scripts come from the disc (\SCN\DG.SCN, the same file the game reads); the
 * shared one (0) is the game's own copy in memory. */
extern uint8_t *MAPHEAD_SCRIPT_PTR;
extern uint16_t CURRENT_SCRIPT_ID;
extern int32_t MONEY;
int32_t isTriggerSet(uint16_t trigger);
uint8_t readPStat(uint8_t index);
uint8_t getCardAmount(int32_t card);
int32_t _hasMove(int32_t move);
uint8_t getItemCount(uint8_t type);
int16_t *getStatsPointer(int32_t stat);
static uint8_t *dg_scn;
static uint32_t dg_size;
static int dg_state;   /* 0 not read, 1 read, -1 missing */
static const uint8_t *scr_get(int id, uint32_t *len) {
    if (id == 0) { *len = 0x8000; return MAPHEAD_SCRIPT_PTR; }
    if (dg_state == 0) { dg_scn = read_file("\\SCN\\DG.SCN;1", &dg_size); dg_state = dg_scn && dg_size > 0x2000 ? 1 : -1; }
    if (dg_state != 1 || id < 0 || id >= 2047) return 0;
    const uint8_t *t = dg_scn + id * 4;
    uint32_t o = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24, e = t[4] | t[5] << 8 | t[6] << 16 | (uint32_t)t[7] << 24;
    if (e <= o || e > dg_size) return 0;
    *len = e - o;
    return dg_scn + o;
}
static int u16_(const uint8_t *s, uint32_t p) { return s[p] | s[p + 1] << 8; }
static int scr_section(const uint8_t *s, uint32_t len, int sec) {   /* as getScriptSection */
    for (uint32_t p = 2; p + 4 <= len && p < 0x1000; p += 4) {
        int id = u16_(s, p);
        if (id == sec) { int o = u16_(s, p + 2); return (uint32_t)o < len ? o : -1; }
        if (id == 0xffff) return -1;
    }
    return -1;
}
/* bytes after the opcode (0xff: not a plain instruction) */
static const uint8_t OPLEN[256] = {
    [0x11] = 0, [0x12] = 0, [0x13] = 3, [0x14] = 5, [0x15] = 1, [0x16] = 3, [0x17] = 5, [0x1B] = 1, [0x1C] = 3, [0x1D] = 3,
    [0x1E] = 3, [0x1F] = 3, [0x20] = 3, [0x21] = 1, [0x22] = 1, [0x23] = 1, [0x24] = 3, [0x25] = 1, [0x26] = 3, [0x27] = 1,
    [0x28] = 3, [0x29] = 3, [0x2A] = 5, [0x2B] = 5, [0x2C] = 10, [0x2D] = 1, [0x2E] = 1, [0x2F] = 1, [0x30] = 1, [0x31] = 3,
    [0x32] = 3, [0x33] = 3, [0x34] = 3, [0x35] = 3, [0x36] = 3, [0x37] = 1, [0x38] = 5, [0x39] = 5, [0x3A] = 3, [0x3B] = 3,
    [0x3C] = 3, [0x3D] = 1, [0x3E] = 1, [0x3F] = 3, [0x46] = 1, [0x47] = 3, [0x48] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 3,
    [0x4C] = 3, [0x4D] = 3, [0x4E] = 7, [0x4F] = 5, [0x50] = 3, [0x51] = 3, [0x52] = 7, [0x53] = 3, [0x54] = 1, [0x55] = 7,
    [0x56] = 3, [0x57] = 3, [0x58] = 1, [0x5A] = 3, [0x5B] = 1, [0x5C] = 1, [0x5D] = 1, [0x5E] = 1, [0x5F] = 1, [0x64] = 1,
    [0x65] = 1, [0x66] = 1, [0x67] = 3, [0x68] = 3, [0x69] = 1, [0x6A] = 3, [0x6C] = 7, [0x6D] = 3, [0x6E] = 7, [0x6F] = 3,
    [0x70] = 3, [0x71] = 9, [0x72] = 5, [0x73] = 5, [0x74] = 5, [0x75] = 11, [0x76] = 1, [0x77] = 5, [0x78] = 1, [0x79] = 1,
    [0x7A] = 3, [0x7B] = 1, [0x7C] = 7, [0x7D] = 9, [0x7E] = 3, [0xFB] = 5, [0xFC] = 0, [0xFD] = 0, [0xFE] = 0, [0xFF] = 0,
};
static int op_known(int op) { return (op >= 0x10 && op <= 0x3F) || (op >= 0x46 && op <= 0x58) || (op >= 0x5A && op <= 0x5F) || (op >= 0x64 && op <= 0x7E) || op >= 0xFB; }
static uint32_t text_end(const uint8_t *s, uint32_t len, uint32_t p) {   /* past a textbox's text (see showTextbox) */
    while (p + 4 <= len) {
        if (s[p] == 3) { p += 4; continue; }
        if (s[p] == 13 && s[p + 2] == 0) return p + 4;
        p += 2;
    }
    return len;
}
static int cmp_(int op, uint32_t a, uint32_t b) {
    switch (op & 7) { case 0: return a == b; case 1: return a != b; case 2: return a >= b; case 3: return a <= b; case 4: return a > b; case 5: return a < b; }
    return 1;
}
static int cmp_s(int op, int a, int b) {
    switch (op & 7) { case 0: return a == b; case 1: return a != b; case 2: return a >= b; case 3: return a <= b; case 4: return a > b; case 5: return a < b; }
    return 1;
}
#define SEV_WARP 1   /* goal: a change of map */
#define SEV_ACT 2    /* goal: anything that does something */
#define SEV_NPC 3    /* goal: an instruction about the Digimon sev_npc (it walks, speaks, is looked at...) */
#define SEV_BATTLE 4 /* goal: a battle (START_BATTLE), on any answer */
#define SEV_UNKNOWN 0x10000   /* could not be read: taken as allowed */
static int sev_npc;
static int mentions_npc(const uint8_t *s, uint32_t p, int id) {   /* the instructions that name a Digimon (script id) */
    switch (s[p]) {
    case 0x1B: case 0x4A: case 0x4D: case 0x4E: case 0x52: case 0x54: case 0x6C: case 0x6E: case 0x72: case 0x73: case 0x48: case 0x7E:
        return s[p + 1] == id;
    case 0x4C: return s[p + 2] == id || s[p + 3] == id;
    case 0x50: case 0x56: case 0x6A: return s[p + 2] == id;
    case 0x51: case 0x53: case 0x6D: case 0x6F: return s[p + 1] == id || s[p + 3] == id;
    }
    return 0;
}
/* from (script, offset): 0 = the goal cannot be reached now; otherwise the map it leads to + 1 (SEV_WARP; 256 when
 * the script picks it), 1 (SEV_ACT), or SEV_UNKNOWN */
static int sev_run(int goal, int sid, int off) {
    struct { int16_t sid; uint16_t off; uint8_t depth; struct { int16_t sid; uint16_t off; } ret[4]; } st[24];
    uint32_t seen[64]; int nseen = 0, nst = 0, budget = 3000;
    st[nst].sid = (int16_t)sid; st[nst].off = (uint16_t)off; st[nst].depth = 0; nst++;
    while (nst > 0) {
        nst--;
        int cs = st[nst].sid, depth = st[nst].depth; uint32_t p = st[nst].off;
        struct { int16_t sid; uint16_t off; } ret[4];
        memcpy(ret, st[nst].ret, sizeof ret);
        uint32_t len; const uint8_t *s = scr_get(cs, &len);
        if (!s) return SEV_UNKNOWN;
        for (;;) {
            if (--budget < 0) return SEV_UNKNOWN;
            if (p >= len) break;
            uint32_t key = (uint32_t)cs << 16 | p; int dup = 0;   /* a place already followed: nothing new there */
            for (int i = 0; i < nseen; i++) if (seen[i] == key) { dup = 1; break; }
            if (dup) break;
            if (nseen < 64) seen[nseen++] = key;
            int op = s[p];
            if (!op_known(op)) return SEV_UNKNOWN;
            if (op == 0xFE || op == 0xFF) break;
            if (op == 0x66 && goal == SEV_BATTLE) return 1;                       /* START_BATTLE */
            if (op == 0x4B) { if (goal == SEV_WARP) return s[p + 1] + 1; if (goal == SEV_ACT) return 1; break; }   /* WARP_TO screen, exit, section */
            if (op == 0x58) { if (goal == SEV_NPC || goal == SEV_BATTLE) break; return goal == SEV_WARP ? 256 : 1; }   /* TELEPORT (map in pstats) */
            if (op == 0x16) { p = (uint32_t)u16_(s, p + 2); continue; }             /* JUMP_TO */
            if (op == 0x13 || op == 0x14 || op == 0x17) {                            /* JUMP_AND_LINK, ..._TO_FILE(_AND_LINK) */
                if (op != 0x17) { if (depth >= 4) return SEV_UNKNOWN; ret[depth].sid = (int16_t)cs; ret[depth].off = (uint16_t)(p + 1 + OPLEN[op]); depth++; }
                if (op == 0x13) { p = (uint32_t)u16_(s, p + 2); continue; }
                int ns = u16_(s, p + 2), sec = u16_(s, p + 4);
                const uint8_t *s2 = scr_get(ns, &len);
                if (!s2) return SEV_UNKNOWN;
                int o2 = scr_section(s2, len, sec);
                if (o2 < 0) break;
                cs = ns; s = s2; p = (uint32_t)o2;
                continue;
            }
            if (op == 0x15) {                                                        /* JUMP_RETURN */
                if (depth == 0) break;
                depth--; cs = ret[depth].sid; p = ret[depth].off;
                s = scr_get(cs, &len);
                if (!s) return SEV_UNKNOWN;
                continue;
            }
            if (op == 0x18) {                                                        /* SWITCH pstat, count, offsets */
                int n = u16_(s, p + 2), v = readPStat(s[p + 1]);
                if (n <= 0) break;
                if (v >= n) v = n - 1;
                p = (uint32_t)u16_(s, p + 4 + v * 2);
                continue;
            }
            if (op == 0x19) {                                                        /* IF: as scriptIfInstruction */
                uint32_t q = p + 2; int result = 0, jumped = 0;
                for (;;) {
                    if (q + 2 > len) return SEV_UNKNOWN;
                    int c = s[q], cond = 1;
                    if (c == 0x19) { q += 2; break; }
                    switch (c & 0x38) {
                    case 0x00: cond = isTriggerSet((uint16_t)u16_(s, q + 2)) == 1; if (c & 7) cond = !cond; q += 4; break;
                    case 0x08: cond = cmp_(c, readPStat(s[q + 2]), s[q + 3]); q += 4; break;
                    case 0x10: if (result == 1) { q = (uint32_t)u16_(s, q + 2); jumped = 1; } else q += 4; break;
                    case 0x18: if (result == 0) { q = (uint32_t)u16_(s, q + 2); jumped = 1; } else q += 4; break;
                    case 0x20:
                        switch (c & 7) {
                        case 0: { int st_ = s[q + 2]; int16_t *v = getStatsPointer(st_);
                                  cond = st_ == 9 ? cmp_s(s[q + 3], *v, (int16_t)u16_(s, q + 4)) : cmp_(s[q + 3], (uint16_t)*v, (uint32_t)u16_(s, q + 4)); q += 6; break; }
                        case 1: cond = cmp_(s[q + 3], getCardAmount(s[q + 2]), (uint32_t)u16_(s, q + 4)); q += 6; break;
                        case 2: cond = _hasMove(s[q + 2]); if (s[q + 3]) cond = cond == 0; q += 4; break;
                        case 3: cond = (PARTNER_PARA.condition & s[q + 2]) != 0; if (s[q + 3]) cond = !cond; q += 4; break;
                        case 4: cond = cmp_(s[q + 3], getItemCount(s[q + 2]), (uint32_t)u16_(s, q + 4)); q += 6; break;
                        case 5: { int32_t v = (int32_t)(s[q + 4] | s[q + 5] << 8 | s[q + 6] << 16 | (uint32_t)s[q + 7] << 24); cond = cmp_s(s[q + 3], MONEY, v); q += 8; break; }
                        default: return SEV_UNKNOWN;
                        }
                        break;
                    default: return SEV_UNKNOWN;
                    }
                    if (jumped) break;
                    if ((c & 0x38) == 0x10 || (c & 0x38) == 0x18) continue;
                    if (c & 0x80) result = result == 1 && cond == 1;
                    else if (c & 0x40) result = result == 1 || cond == 1;
                    else result = cond;
                }
                p = q;
                continue;
            }
            if (op == 0x10) {                                                        /* SET_SELECTION: every answer */
                if (goal == SEV_ACT) return 1;
                int n = s[p + 1];
                for (int i = 0; i < n && nst < 24; i++) {
                    st[nst].sid = (int16_t)cs; st[nst].off = (uint16_t)u16_(s, p + 2 + i * 2); st[nst].depth = (uint8_t)depth;
                    memcpy(st[nst].ret, ret, sizeof ret); nst++;
                }
                break;
            }
            if (goal == SEV_NPC && mentions_npc(s, p, sev_npc)) return 1;
            if (goal == SEV_ACT && op != 0x1E && op != 0x1F && op != 0x20 && op != 0x24 && op != 0x7A) return 1;
            if (op == 0x1A) { p = text_end(s, len, p + 2); continue; }
            if (op == 0x6B) { p += 2; while (p < len && s[p] != 0xff) p++; p++; continue; }   /* DATA */
            p += 1 + OPLEN[op];
        }
    }
    return 0;
}
/* a section of the map's script: what it leads to now (see sev_run); no such section -1, the script cannot be read -2 */
static int sev_section(int goal, int sec) {
    uint32_t len;
    if (CURRENT_SCRIPT_ID == 0xffff) return -2;
    const uint8_t *s = scr_get(CURRENT_SCRIPT_ID, &len);
    if (!s) return -2;
    int o = scr_section(s, len, sec);
    if (o < 0) return -1;
    return sev_run(goal, CURRENT_SCRIPT_ID, o);
}
/* a Digimon of the map that fights: its script (when touched or talked to) can start a battle now; if the script
 * cannot be read, the bits it would give */
static int npc_fights(int i) {
    int r = sev_section(SEV_BATTLE, NPC_ENTITIES[i - 2].scriptId);
    if (r == SEV_UNKNOWN || r == -2) return NPC_ENTITIES[i - 2].bits > 0;
    return r > 0;
}
static int free_tile(int x, int y) { return x >= 0 && x < 100 && y >= 0 && y < 100 && !(MAP_COLLISION_DATA[x + y * 100] & 0x80); }
/* only what the tamer can reach is shown (closed paths and what is behind them are walls in MAP_COLLISION_DATA until
 * their event): the tiles reached from where he stands */
static uint8_t reach[100 * 100];
static uint16_t reach_q[100 * 100];
static void flood(int sx, int sy) {
    memset(reach, 0, sizeof reach);
    if (!free_tile(sx, sy)) {   /* standing on an edge: the nearest free tile */
        int found = 0;
        for (int r = 1; r <= 3 && !found; r++)
            for (int dy = -r; dy <= r && !found; dy++)
                for (int dx = -r; dx <= r; dx++) if (free_tile(sx + dx, sy + dy)) { sx += dx; sy += dy; found = 1; break; }
        if (!found) return;
    }
    int qh = 0, qt = 0;
    reach[sx + sy * 100] = 1; reach_q[qt++] = (uint16_t)(sx + sy * 100);
    while (qh < qt) {
        int c = reach_q[qh++], x = c % 100, y = c / 100;
        static const int8_t D[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        for (int d = 0; d < 4; d++) {
            int nx = x + D[d][0], ny = y + D[d][1];
            if (free_tile(nx, ny) && !reach[nx + ny * 100]) { reach[nx + ny * 100] = 1; reach_q[qt++] = (uint16_t)(nx + ny * 100); }
        }
    }
}
static int walk(int x, int y) { return x >= 0 && x < 100 && y >= 0 && y < 100 && reach[x + y * 100]; }
static int near_reach(int x, int y) {   /* on a reached tile or touching one (Digimon and items stand near edges) */
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) if (walk(x + dx, y + dy)) return 1;
    return 0;
}
static void arrow(int cx, int cy, int dir, uint16_t c) {   /* a small arrow pointing out of the map: 0 right 1 down 2 left 3 up */
    for (int i = 0; i < 9; i++) {           /* i: distance from the tip */
        int hw = i < 5 ? i : 1;              /* head, then the shaft */
        for (int j = -hw; j <= hw; j++) {
            int a = 4 - i, b = j;
            int x = dir == 0 ? a : dir == 2 ? -a : b, y = dir == 1 ? a : dir == 3 ? -a : b;
            px(cx + x, cy + y, c);
        }
    }
}
/* the same arrow toward any direction (ux, uy: a unit vector on the screen) */
static void arrow_dir(int cx, int cy, float ux, float uy, uint16_t c) {
    for (int y = -6; y <= 6; y++)
        for (int x = -6; x <= 6; x++) {
            float a = x * ux + y * uy, b = -x * uy + y * ux, t = 4.0f - a;   /* t: distance from the tip */
            if (t < -0.5f || t > 8.5f) continue;
            float hw = t < 4.5f ? t : 1.0f;
            if (b >= -hw - 0.5f && b <= hw + 0.5f) px(cx + x, cy + y, c);
        }
}
static int strength(const Stats *st) { return st->base.hp / 10 + st->base.off + st->base.def + st->base.speed + st->base.brain; }
/* the portrait of any Digimon in the sheet at 512,256 (16x16, 2nd picture at u + 16, colours at 112,488 + row):
 *  - the 62 that can be raised: EVO_CHART_BOXES;
 *  - those that have a card: the card's picture (renderCardsView: u = card % 8 * 32, v = card / 8 * 16, row
 *    CARD_SPRITE_CLUT);
 *  - the rest (the map's own copies, as ModokiBetamon): the one with the same skeleton (bones, size).
 * 0 if none. */
typedef struct { uint8_t digimonId, spriteId; int16_t meritValue; } PCardData;
extern PCardData CARD_DATA[66];
extern uint8_t CARD_SPRITE_CLUT[66];
static int portrait_direct(int type, int *u, int *v, int *row) {
    if (type >= 1 && type <= 62) { *u = EVO_CHART_BOXES[type - 1].u; *v = EVO_CHART_BOXES[type - 1].v; *row = EVO_CHART_BOXES[type - 1].clut; return 1; }
    for (int c = 1; c < 66; c++)
        if (CARD_DATA[c].digimonId == type) { *u = (c % 8) * 32; *v = (c / 8) * 16; *row = CARD_SPRITE_CLUT[c]; return 1; }
    return 0;
}
static struct { int type, map, ok, u, v, row; } pcache[12];
static int pcache_next;
static int portrait_of(Entity *e, int *u, int *v, int *row) {
    int type = e->type;
    if (portrait_direct(type, u, v, row)) return 1;
    /* without a picture of its own: the town's copies (types 125 on, "NPC" Greymon, Betamon...) are the same
     * Digimon as one of the partner's: its picture (same skeleton, same size). The others (SnowAgumon, IceDevimon,
     * MetalEtemon...) share a skeleton with another Digimon but not its colours: no picture, the map draws their
     * own model (model_icon) */
    if (type < 125) return 0;
    for (int i = 0; i < 12; i++)
        if (pcache[i].type == type && pcache[i].map == CURRENT_SCREEN + 1) { *u = pcache[i].u; *v = pcache[i].v; *row = pcache[i].row; return pcache[i].ok; }
    int k = pcache_next; pcache_next = (pcache_next + 1) % 12;
    pcache[k].type = type; pcache[k].map = CURRENT_SCREEN + 1; pcache[k].ok = 0;
    const DigimonPara *me = &DIGIMON_DATA[type];
    int best = -1, bestd = 1 << 30;
    for (int t = 1; t < NUM_DIGIMON; t++) {
        int uu, vv, rr;
        if (t == type || DIGIMON_DATA[t].boneCount != me->boneCount || !portrait_direct(t, &uu, &vv, &rr)) continue;
        if (t >= 63) continue;   /* (one of the partner's) */
        int d = abs(DIGIMON_DATA[t].radius - me->radius) + abs(DIGIMON_DATA[t].height - me->height);
        if (d < bestd) { bestd = d; best = t; }
    }
    if (best < 0 || bestd > me->height / 4 + 20) return 0;
    portrait_direct(best, u, v, row);
    pcache[k].ok = 1; pcache[k].u = *u; pcache[k].v = *v; pcache[k].row = *row;
    return 1;
}
/* ---- a picture for every Digimon: the ones without a portrait of their own take the game's portrait of the
 * Digimon whose model texture is the same picture (its look-alike), as it is. Each Digimon's texture is in
 * \CHDAT\ALLTIM.TIM (9 sectors per kind, at kind * 9). None alike (bosses, people): its little model picture. ---- */
static uint32_t alltim_lba;
/* a kind's whole texture (16 palettes + 128x128 4-bit picture) to buf; 0 if it can't be read */
static int read_tim(int type, uint8_t *buf) {
    if (!alltim_lba) { CdlFILE f; if (!CdSearchFile(&f, "\\CHDAT\\ALLTIM.TIM;1")) return 0; alltim_lba = (uint32_t)CdPosToInt(&f.pos); }
    if (type < 0 || type >= NUM_DIGIMON || !port_disc_read(alltim_lba + (uint32_t)type * 9, 9, buf)) return 0;
    if (buf[0] != 0x10 || !(buf[4] & 8) || (buf[16] | buf[17] << 8) * (buf[18] | buf[19] << 8) < 16) return 0;
    return 1;
}
static const uint8_t *tim_pixels(const uint8_t *b) {
    uint32_t ln = b[8] | b[9] << 8 | b[10] << 16;
    return b + 8 + ln + 12;
}
static struct { int16_t type, base; int u, v, row; } rc[16];
static int rc_next;
static uint8_t tim_me[0x4800], tim_cand[0x4800];
/* the Digimon with a portrait whose texture is most like this one's: a colour variant is the same picture with
 * other colours, so most of its drawn texels match (the empty ones don't count). First among those with the same
 * skeleton; if none is alike, among all (bosses: once per kind). *same: alike in thousandths; -1 none */
static int tim_alike(int t, int have) {
    if (!have || !read_tim(t, tim_cand)) return 0;
    const uint32_t *pa = (const uint32_t *)tim_pixels(tim_me), *pb = (const uint32_t *)tim_pixels(tim_cand);
    int eq = 0, nz = 0;
    for (int i = 0; i < 4096; i++) if (pa[i] | pb[i]) { nz++; eq += pa[i] == pb[i]; }
    return nz ? eq * 1000 / nz : 0;
}
static int pic_base(int type, int *same) {
    const DigimonPara *me = &DIGIMON_DATA[type];
    int best = -1, bests = -1, bestd = 1 << 30;
    int have = read_tim(type, tim_me);
    for (int pass = 0; pass < 2 && bests < 400; pass++)
        for (int t = 1; t < NUM_DIGIMON; t++) {
            int uu, vv, rr, sb = DIGIMON_DATA[t].boneCount == me->boneCount;
            if (t == type || sb != !pass || !portrait_direct(t, &uu, &vv, &rr)) continue;
            int sm = tim_alike(t, have);
            int d = abs(DIGIMON_DATA[t].radius - me->radius) + abs(DIGIMON_DATA[t].height - me->height);
            if (pass && sm < 400) continue;   /* (another skeleton: only if it is the same picture) */
            if (sm > bests || (sm == bests && d < bestd)) { bests = sm; bestd = d; best = t; }
        }
    *same = bests;
    return bests >= 400 ? best : -1;   /* nothing alike: its little model picture */
}
/* the 16x16 picture of any Digimon (its portrait, or the nearest one in its colours); 0 if there is none */
static int digi_pic(Entity *e, uint16_t pic[256]) {
    int u, v, row, type = e->type;
    if (type < 0 || type >= NUM_DIGIMON || assets_state != 1) return 0;
    if (portrait_direct(type, &u, &v, &row)) { sprite16(pic, 512, 256, u + sheet_frame(), v, 112, 488 + row); return 1; }
    int k;
    for (k = 0; k < 16; k++) if (rc[k].type == type + 1) break;
    if (k == 16) {   /* once per kind */
        k = rc_next; rc_next = (rc_next + 1) & 15;
        rc[k].type = (int16_t)(type + 1); rc[k].base = -1;
        int same, b = pic_base(type, &same);
        if (b < 0) return 0;
        rc[k].base = (int16_t)b;
        portrait_direct(b, &rc[k].u, &rc[k].v, &rc[k].row);
    }
    if (rc[k].base < 0) return 0;
    sprite16(pic, 512, 256, rc[k].u + sheet_frame(), rc[k].v, 112, 488 + rc[k].row);
    return 1;
}
static struct { int16_t x, y, id; float ux, uy; } map_arr[24];   /* the exits' arrows, drawn last */
static int map_narr;
static int16_t map_sx_target[12];   /* where the exits run by the script lead (hits 11..22) */
static int map_nsx;
static uint8_t trig_here[120];   /* the trigger values present on this map */
/* the map turns with the camera, at its exact angle: what is "forward" on the screen above is up on the map
 * (GS_VIEWPOINT: from vp the camera looks at vr). In tiles, forward is (ux, uy) (x east, y south); a tile point t
 * goes on the screen at centre + scale * R (t - c), with R = [[-uy, ux], [-ux, -uy]] (forward -> up) */
static int MX = 2, MY = 25, MW = 316, MH = 213;   /* where the map goes (the home screen puts it beside the buttons) */
extern GsRVIEW2 GS_VIEWPOINT;
static float mp_ux, mp_uy = -1, mp_s = 8, mp_cx, mp_cy, mp_scx, mp_scy;   /* forward; pixels per tile; centres */
static void map_turn(void) {
    float fx = (float)(GS_VIEWPOINT.vrx - GS_VIEWPOINT.vpx), fz = (float)(GS_VIEWPOINT.vrz - GS_VIEWPOINT.vpz);
    float l = sqrtf(fx * fx + fz * fz);
    if (l < 1) { mp_ux = 0; mp_uy = -1; return; }
    mp_ux = fx / l; mp_uy = -fz / l;   /* world +z is north = tile -y */
}
static void mpos(int x16, int y16, int *cx, int *cy) {   /* a point of the map (tiles x16) on the screen */
    float dx = x16 / 16.0f - mp_cx, dy = y16 / 16.0f - mp_cy;
    *cx = (int)(mp_scx + mp_s * (-mp_uy * dx + mp_ux * dy) + 0.5f);
    *cy = (int)(mp_scy + mp_s * (-mp_ux * dx - mp_uy * dy) + 0.5f);
}
/* the floor, turned: every pixel of the map's window asks which tile it is on; kept until something changes */
static uint8_t mp_mask[316 * 213];
static void map_floor(uint16_t floor, uint16_t edge) {
    static uint32_t key[8];
    uint32_t sig = 0;
    for (int i = 0; i < 100 * 100; i++) if (reach[i]) sig = sig * 31 + (uint32_t)i;
    int x0 = MX + 3, y0 = MY + 21, w = MW - 6, h = MH - 24;
    uint32_t k2[8] = { sig, (uint32_t)(int)(mp_ux * 4096), (uint32_t)(int)(mp_uy * 4096), (uint32_t)(int)(mp_s * 256), (uint32_t)x0, (uint32_t)y0, (uint32_t)(w << 16 | h), CURRENT_SCREEN };
    if (memcmp(key, k2, sizeof key)) {
        memcpy(key, k2, sizeof key);
        /* 16.16: the tile of the window's first pixel, and the steps for one pixel right / down */
        float ix = 1.0f / mp_s;
        float sx = mp_cx + ix * (-mp_uy * (x0 - mp_scx) - mp_ux * (y0 - mp_scy)), sy = mp_cy + ix * (mp_ux * (x0 - mp_scx) - mp_uy * (y0 - mp_scy));
        int32_t ax = (int32_t)(sx * 65536), ay = (int32_t)(sy * 65536);
        int32_t dxx = (int32_t)(-mp_uy * ix * 65536), dxy = (int32_t)(mp_ux * ix * 65536);   /* one pixel right */
        int32_t dyx = (int32_t)(-mp_ux * ix * 65536), dyy = (int32_t)(-mp_uy * ix * 65536);  /* one pixel down */
        for (int j = 0; j < h; j++) {
            int32_t tx = ax + dyx * j, ty = ay + dyy * j;
            for (int i = 0; i < w; i++, tx += dxx, ty += dxy) {
                int cx = tx >> 16, cy = ty >> 16;
                mp_mask[j * w + i] = tx >= 0 && ty >= 0 && cx < 100 && cy < 100 && reach[cx + cy * 100];
            }
        }
        for (int j = 0; j < h; j++)   /* 2 = the edge: floor beside nothing */
            for (int i = 0; i < w; i++) {
                uint8_t *q = &mp_mask[j * w + i];
                if (!*q) continue;
                if (i == 0 || j == 0 || i == w - 1 || j == h - 1 || !(q[-1] & 3) || !(q[1] & 3) || !(q[-w] & 3) || !(q[w] & 3)) *q |= 4;
            }
        for (int i = 0; i < w * h; i++) if (mp_mask[i] & 4) mp_mask[i] = 2;
    }
    for (int j = 0; j < h; j++) {
        uint16_t *d = fb + (y0 + j) * W + x0;
        const uint8_t *q = mp_mask + j * w;
        for (int i = 0; i < w; i++) if (q[i]) d[i] = q[i] == 2 ? edge : floor;
    }
}
static void tab_map(void) {
    box(MX, MY, MW, MH);
    map_nhit = 0;
    int m = CURRENT_SCREEN;
    if (map_name_ok(m)) text_sjis_max(MX + 8, MY + 5, MAP_NAME_PTR[MAP_ENTRIES[m].loadingName], C_YELLOW, MW - 16);
    hline(MX + 4, MY + 19, MW - 8, C_EDGE);
    if (ENTITY_TABLE[0] && ENTITY_TABLE[0]->posData) {
        int tx, tz;
        world_tile(ENTITY_TABLE[0]->posData->location.vx, ENTITY_TABLE[0]->posData->location.vz, &tx, &tz);
        flood(tx, tz);
    } else memset(reach, 0, sizeof reach);
    map_turn();
    int x0 = 100, y0 = 100, x1 = -1, y1 = -1;
    float rx0 = 1e9f, ry0 = 1e9f, rx1 = -1e9f, ry1 = -1e9f;
    for (int y = 0; y < 100; y++)
        for (int x = 0; x < 100; x++)
            if (reach[x + y * 100]) {
                if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                float cx = x + 0.5f, cy = y + 0.5f, rx = -mp_uy * cx + mp_ux * cy, ry = -mp_ux * cx - mp_uy * cy;   /* turned */
                if (rx < rx0) rx0 = rx; if (rx > rx1) rx1 = rx; if (ry < ry0) ry0 = ry; if (ry > ry1) ry1 = ry;
            }
    if (x1 < 0 || (x1 - x0 > 90 && y1 - y0 > 90)) { text(MX + 10, MY + 35, "Sin mapa aquí", C_GREY); return; }
    {   /* it fits the window: pixels per tile, and the turned box's centre in the window's centre */
        float wr = rx1 - rx0 + 1.4f, hr = ry1 - ry0 + 1.4f, aw = (float)(MW - 20), ah = (float)(MH - 37);
        mp_s = aw / wr < ah / hr ? aw / wr : ah / hr;
        if (mp_s > 16) mp_s = 16;
        float mrx = (rx0 + rx1) / 2, mry = (ry0 + ry1) / 2;   /* back from turned to tiles: R^T */
        mp_cx = -mp_uy * mrx - mp_ux * mry; mp_cy = mp_ux * mrx - mp_uy * mry;
        mp_scx = MX + MW / 2.0f; mp_scy = MY + 19 + (MH - 19) / 2.0f;
    }
    uint16_t map_edge = look == 1 ? RGB(140, 245, 255) : look == 2 ? RGB(230, 240, 200) : C_EDGE;
    map_floor(look == 1 ? RGB(24, 92, 170) : look == 2 ? RGB(70, 110, 140) : RGB(50, 70, 92), map_edge);
    int sx0 = (int)(mp_scx - (rx1 - rx0 + 1) * mp_s / 2), sx1 = (int)(mp_scx + (rx1 - rx0 + 1) * mp_s / 2);
    int sy0 = (int)(mp_scy - (ry1 - ry0 + 1) * mp_s / 2), sy1 = (int)(mp_scy + (ry1 - ry0 + 1) * mp_s / 2);
    /* exits: the middle of each exit's tiles, an arrow toward the nearest edge of the map. The map's own exits
     * (triggers 110..119, MAP_WARPS) and the ones run by the map's script (steps 51..79, the confirm button
     * 80..109), all only where the tamer can walk now (the game runs them from the tile he stands on); the
     * script's ones only if their script changes the map now (see sev_run): a building not built yet,
     * an entrance that opens later, are not shown */
    map_nsx = 0; map_narr = 0;
    static int tsx[120], tsy[120], tn[120];   /* the tiles of each trigger, in one pass */
    static int tfx[120], tfy[120], tfn[120];  /* the floor touching them (where the tamer comes from) */
    memset(tn, 0, sizeof tn); memset(tsx, 0, sizeof tsx); memset(tsy, 0, sizeof tsy);
    memset(tfn, 0, sizeof tfn); memset(tfx, 0, sizeof tfx); memset(tfy, 0, sizeof tfy);
    for (int y = 0; y < 100; y++)
        for (int x = 0; x < 100; x++) {
            int v = MAP_COLLISION_DATA[x + y * 100];
            if (v >= 51 && v < 120 && reach[x + y * 100]) {   /* (the tamer must stand on it) */
                tsx[v] += x; tsy[v] += y; tn[v]++;
                static const int8_t N4[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                for (int d = 0; d < 4; d++) {
                    int nx = x + N4[d][0], ny = y + N4[d][1];
                    if (walk(nx, ny) && MAP_COLLISION_DATA[nx + ny * 100] != v) { tfx[v] += nx; tfy[v] += ny; tfn[v]++; }
                }
            }
        }
    for (int v = 51; v < 120; v++) {
        int sx = tsx[v], sy = tsy[v], n = tn[v], target;
        trig_here[v] = n > 0;
        if (!n) continue;
        if (v >= 110) target = MAP_WARPS.targetMap[v - 110];
        else {
            int r = sev_section(SEV_WARP, v);
            if (r == SEV_UNKNOWN || r == -2) r = 256;   /* cannot tell: shown, without a name */
            if (r <= 0 || r - 1 == m) continue;
            target = r - 1;
        }
        int id = v >= 110 ? v - 110 + 1 : 11 + map_nsx;
        if (v < 110) { if (map_nsx >= 12) continue; map_sx_target[map_nsx++] = (int16_t)target; }
        int cx, cy;
        mpos(sx * 16 / n + 8, sy * 16 / n + 8, &cx, &cy);
        /* it points the way the tamer walks into it: from the floor beside it to it (turned like the map) */
        float ex = 0, ey = 0;
        if (tfn[v]) { ex = (float)sx / n - (float)tfx[v] / tfn[v]; ey = (float)sy / n - (float)tfy[v] / tfn[v]; }
        float qx = -mp_uy * ex + mp_ux * ey, qy = -mp_ux * ex - mp_uy * ey, ql = qx * qx + qy * qy;
        if (ql < 0.04f) {   /* floor on every side (a band across a path): toward the nearest edge of the map */
            int dl = cx - sx0, dr = sx1 - cx, du = cy - sy0, dd = sy1 - cy, best = dr;
            qx = 1; qy = 0;
            if (dd < best) { best = dd; qx = 0; qy = 1; }
            if (dl < best) { best = dl; qx = -1; qy = 0; }
            if (du < best) { best = du; qx = 0; qy = -1; }
        } else { float l = sqrtf(ql); qx /= l; qy /= l; }
        if (map_narr < 24) { map_arr[map_narr].x = (int16_t)cx; map_arr[map_narr].y = (int16_t)cy; map_arr[map_narr].ux = qx; map_arr[map_narr].uy = qy; map_arr[map_narr].id = (int16_t)id; map_narr++; }
        if (map_nhit < 24) { map_hits[map_nhit][0] = id; map_hits[map_nhit][1] = cx; map_hits[map_nhit][2] = cy; map_nhit++; }
    }
    /* poop and the items lying on the ground (DROPPED_ITEMS: the game's item pictures at 320,0), outlined */
    {
        static uint16_t pic[256];
        for (int i = 0; i < 100; i++)
            if (WORLD_POOP[i].size && WORLD_POOP[i].map == m && assets_state == 1 && near_reach(WORLD_POOP[i].x, WORLD_POOP[i].y)) {
                for (int q = 0; q < 256; q++) pic[q] = 0;
                const uint16_t *clut = &pv[488 * 1024 + 96];
                for (int j = 0; j < 12; j++) for (int q = 0; q < 12; q++) {
                    int su = 0x60 + q; uint16_t t = pv[(0xc8 + j) * 1024 + 320 + (su >> 2)], c = clut[(t >> ((su & 3) * 4)) & 15];
                    pic[(j + 2) * 16 + q + 2] = c ? (c565(c) ? c565(c) : 1) : 0;
                }
                int px, py;
                mpos(WORLD_POOP[i].x * 16 + 8, WORLD_POOP[i].y * 16 + 8, &px, &py);
                outlined(pic, 16, 16, px - 8, py - 8);
            }
        for (int i = 0; i < 11; i++) {
            int it = DROPPED_ITEMS[i].type;
            if (it == 0xff || it >= 128 || assets_state != 1 || !near_reach(DROPPED_ITEMS[i].tileX, DROPPED_ITEMS[i].tileY)) continue;
            sprite16(pic, 320, 0, (it % 16) * 16, (it / 16) * 16, 224, 488 + ITEM_CLUT_DATA[it]);
            int cx, cy;
            mpos(DROPPED_ITEMS[i].tileX * 16 + 8, DROPPED_ITEMS[i].tileY * 16 + 8, &cx, &cy);
            outlined(pic, 16, 16, cx - 8, cy - 8);
            if (map_nhit < 24) { map_hits[map_nhit][0] = 200 + i; map_hits[map_nhit][1] = cx; map_hits[map_nhit][2] = cy; map_nhit++; }
        }
    }
    /* the Digimon of the map: their portrait (see portrait_of), with the outline; light blue inside = it fights */
    for (int i = 2; i < 10; i++) {
        Entity *en = ENTITY_TABLE[i];
        if (!en || !en->posData || en->type < 0 || en->type >= NUM_DIGIMON || !en->isOnMap) continue;
        int tx, tz;
        world_tile(en->posData->location.vx, en->posData->location.vz, &tx, &tz);
        if (!near_reach(tx, tz)) continue;   /* where he cannot go (yet): not shown */
        /* a Digimon whose event has not come (as Etemon up in the tree of the Bosque Claridad): talking to him, or
         * walking into him, runs nothing now in the map's script */
        { int sid = NPC_ENTITIES[i - 2].scriptId, r = sev_section(SEV_ACT, sid);
          if (r == 0 || r == -1) {   /* nothing of his own: maybe an event of the map's steps / buttons calls him */
              sev_npc = sid;
              for (int v = 51; v < 110 && (r == 0 || r == -1); v++)
                  if (trig_here[v]) { int q = sev_section(SEV_NPC, v); if (q > 0) r = q; }
          }
          if (r == 0 || r == -1) continue; }
        int cx, cy;
        mpos(tx * 16 + 8, tz * 16 + 8, &cx, &cy);
        {
            static uint16_t pic[256];
            int fights = npc_fights(i);
            if (digi_pic(en, pic)) outlined2(pic, 16, 16, cx - 8, cy - 8, fights ? 1 : 2);   /* edge: light blue fights, green not */
            else model_icon(en, cx, cy);   /* (no Digimon with a portrait at all: never so far) */
        }
        if (map_sel == 100 + i) { hline(cx - 11, cy - 11, 22, C_YELLOW); hline(cx - 11, cy + 10, 22, C_YELLOW); vline(cx - 11, cy - 11, 22, C_YELLOW); vline(cx + 10, cy - 11, 22, C_YELLOW); }
        if (map_nhit < 24) { map_hits[map_nhit][0] = 100 + i; map_hits[map_nhit][1] = cx; map_hits[map_nhit][2] = cy; map_nhit++; }
    }
    int tam_x = -1000, tam_y = -1000;   /* the tamer on the screen */
    /* the tamer (his face from the triangle menu) and the partner (its portrait, beside him if they share a tile) */
    if (ENTITY_TABLE[0] && ENTITY_TABLE[0]->posData) {
        int tx, tz;
        world_tile(ENTITY_TABLE[0]->posData->location.vx, ENTITY_TABLE[0]->posData->location.vz, &tx, &tz);
        mpos(tx * 16 + 8, tz * 16 + 8, &tam_x, &tam_y);
        spr(896, 256, 0, 0x14 + 0xc0, 0x14, 0x14, 256, 508, tam_x - 10, tam_y - 12);
    }
    if (ENTITY_TABLE[1] && ENTITY_TABLE[1]->posData && partner_ok()) {
        int tx, tz, ty = PARTNER_ENTITY.digimonEntity.entity.type;
        world_tile(ENTITY_TABLE[1]->posData->location.vx, ENTITY_TABLE[1]->posData->location.vz, &tx, &tz);
        int cx, cy;
        mpos(tx * 16 + 8, tz * 16 + 8, &cx, &cy);
        if (abs(cx - tam_x) < 14 && abs(cy - tam_y) < 14) { cx = tam_x + 16; cy = tam_y - 2; }
        int u, v, row;
        if (assets_state == 1 && portrait_direct(ty, &u, &v, &row)) { static uint16_t pic[256]; sprite16(pic, 512, 256, u + sheet_frame(), v, 112, 488 + row); outlined(pic, 16, 16, cx - 8, cy - 8); }
    }
    /* the exits' arrows, on top of everything (the tamer standing at a door does not hide it) */
    for (int i = 0; i < map_narr; i++) {
        arrow_dir(map_arr[i].x + 1, map_arr[i].y + 1, map_arr[i].ux, map_arr[i].uy, C_SHADOW);
        arrow_dir(map_arr[i].x, map_arr[i].y, map_arr[i].ux, map_arr[i].uy, map_sel == map_arr[i].id ? C_YELLOW : RGB(80, 170, 250));
    }
    /* what was touched */
    if (map_sel >= 1 && map_sel < 11 + map_nsx) {
        int tm = map_sel <= 10 ? MAP_WARPS.targetMap[map_sel - 1] : map_sx_target[map_sel - 11];
        int py = MY + MH - 34;
        popup(MX + 4, py, MW - 8, 30);
        if (tm > 0 && map_name_ok(tm)) { int x = text(MX + 12, py + 8, "Lleva a: ", C_TEXT); text_sjis_max(x, py + 8, MAP_NAME_PTR[MAP_ENTRIES[tm].loadingName], C_YELLOW, MX + MW - 12 - x); }
        else text(MX + 12, py + 8, "Salida", C_TEXT);
    } else if (map_sel >= 102 && map_sel < 110 && ENTITY_TABLE[map_sel - 100]) {
        int i = map_sel - 100;
        NPCEntity *npc = &NPC_ENTITIES[i - 2];
        int ty = ENTITY_TABLE[i]->type;
        int py = MY + MH - 34;
        popup(MX + 4, py, MW - 8, 30);
        int x = text_sjis(MX + 12, py + 8, DIGIMON_NAME(ty), C_YELLOW) + 10;
        if (npc_fights(i)) {
            int a = strength(&npc->digimonEntity.stats), b = strength(&PARTNER_ENTITY.digimonEntity.stats);
            const char *d = a * 4 < b * 3 ? "Fácil" : a * 4 > b * 5 ? "Difícil" : "Parejo";
            char s[32] = "PV ";
            cat_num(s, npc->digimonEntity.stats.base.hp);
            x = text(x, py + 8, s, C_TEXT) + 10;
            text_r(MX + MW - 14, py + 8, d, a * 4 < b * 3 ? RGB(110, 220, 90) : a * 4 > b * 5 ? RGB(240, 70, 60) : RGB(240, 210, 60));
        } else text_r(MX + MW - 14, py + 8, "No pelea", C_GREY);
    }
}
static void map_touch(int x, int y) {
    for (int i = 0; i < map_nhit; i++)
        if (x >= map_hits[i][1] - 11 && x <= map_hits[i][1] + 11 && y >= map_hits[i][2] - 11 && y <= map_hits[i][2] + 11) {
            map_sel = map_sel == map_hits[i][0] ? 0 : map_hits[i][0];
            playSound(0, 2);
            return;
        }
    map_sel = 0;
}

/* ---- i ---- */
uint32_t panel_info_core0, panel_info_core1, panel_info_chipwait, panel_info_tex, panel_info_panel, panel_info_maxgap;
static void pct(char *s, uint32_t tenths) { cat_num(s, (int)(tenths / 10)); strcat(s, ","); cat_num(s, (int)(tenths % 10)); strcat(s, "%"); }
static void tab_info(void) {
    box(2, 25, 316, 213);
    char s[64];
    int y = 32;
    text(10, y, "Digimon World 3DS - rama Decode 17", C_TEXT); y += 16;
    strcpy(s, "juego img/s "); cat_num(s, (int)panel_info_fps); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "núcleo 1 (juego) "); pct(s, panel_info_core0); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "núcleo 2 (dibujo) "); pct(s, panel_info_core1); strcat(s, "  espera "); pct(s, panel_info_chipwait); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "texturas "); pct(s, panel_info_tex); strcat(s, "  panel "); pct(s, panel_info_panel); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "max entre imágenes "); cat_num(s, (int)(panel_info_maxgap / 10)); strcat(s, ","); cat_num(s, (int)(panel_info_maxgap % 10)); strcat(s, " ms"); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "dibujo: "); strcat(s, port_hw ? "chip" : "procesador"); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "sonido: "); strcat(s, port_audio_running && port_audio_running() ? "sí" : "no (falta dspfirm.cdc)"); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "batería "); cat_num(s, (int)panel_info_battery * 20); strcat(s, panel_info_charging ? "% cargando" : "%"); text(10, y, s, C_TEXT); y += 16;
    strcpy(s, "idioma: "); strcat(s, port_esp ? "español (parche)" : "japonés"); text(10, y, s, C_TEXT); y += 16;
    if (port_test_battle) text(10, y, "modo prueba de combate", C_YELLOW);
    text(10, 206, "X: usar los botones abajo (B: salir).", C_GREY);
    text(10, 220, "La luz se apaga sola al minuto.", C_GREY);
}

/* ---- looks (examples: 0 PS1 as now, 1 Decode, 2 PS1 with more life, 3 mix) ---- */
static uint16_t mix565(uint16_t a, uint16_t b, int t) {   /* a..b, t/256 */
    int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31, br = b >> 11, bg_ = (b >> 5) & 63, bb = b & 31;
    return (uint16_t)((ar + ((br - ar) * t >> 8)) << 11 | (ag + ((bg_ - ag) * t >> 8)) << 5 | (ab + ((bb - ab) * t >> 8)));
}
static void vgrad(int x, int y, int w, int h, uint16_t top, uint16_t bot) {
    for (int j = 0; j < h; j++) rect(x, y + j, w, 1, mix565(top, bot, h > 1 ? j * 256 / (h - 1) : 0));
}
static void vgrad_a(int x, int y, int w, int h, uint16_t top, uint16_t bot, int a) {
    for (int j = 0; j < h; j++) blend(x, y + j, w, 1, mix565(top, bot, h > 1 ? j * 256 / (h - 1) : 0), a);
}
/* Decode's background: deep blue to bright blue, a fine grid and brighter "data" blocks that drift */
static void bg_decode(void) {
    vgrad(0, 0, W, H, RGB(6, 26, 84), RGB(18, 86, 190));
    for (int y = 0; y < H; y += 12) blend(0, y, W, 1, RGB(80, 160, 255), 40);
    for (int x = 0; x < W; x += 12) blend(x, 0, 1, H, RGB(80, 160, 255), 40);
    uint32_t t = port_vsync_count / 6;
    for (int k = 0; k < 26; k++) {   /* small squares, as Decode's pattern */
        uint32_t h = (uint32_t)k * 2654435761u;
        int x = (int)((h >> 3) % 27) * 12, y = (int)(((h >> 11) + t * ((k & 3) + 1) / 4) % 20) * 12;
        blend(x + 1, y + 1, 11, 11, RGB(90, 170, 255), 30 + (k % 3) * 20);
    }
}
/* the PS1 background, bluer and brighter, sliding slowly */
static uint16_t bgb[W * H];   /* the PS1 background in blue, made once */
static void bg_ps1_alive(void) {
    static int made;
    if (!made) {
        made = 1;
        for (int i = 0; i < W * H; i++) {
            uint16_t c = bg[i];
            int r = c >> 11, g = (c >> 5) & 63, b = c & 31;
            int l = (r * 2 + g + b * 2) / 3;   /* its light, into blue */
            int nr = l / 3, ng = l * 5 / 6 + 6, nb = l + 9;
            if (nr > 31) nr = 31; if (ng > 63) ng = 63; if (nb > 31) nb = 31;
            bgb[i] = (uint16_t)(nr << 11 | ng << 5 | nb);
        }
    }
    int off = (int)(port_vsync_count / 8) % W;   /* it slides: two copies per row */
    for (int y = 0; y < H; y++) {
        memcpy(fb + y * W, bgb + y * W + off, (size_t)(W - off) * 2);
        if (off) memcpy(fb + y * W + W - off, bgb + y * W, (size_t)off * 2);
    }
}
/* a Decode frame: navy inside, a bright cyan edge with a glow, the corners cut */
static void frame_dec(int x, int y, int w, int h, int sel) {
    if (sel) vgrad(x + 2, y + 2, w - 4, h - 4, RGB(226, 60, 150), RGB(150, 20, 90));
    else vgrad_a(x + 2, y + 2, w - 4, h - 4, RGB(16, 40, 90), RGB(6, 18, 48), 215);
    uint16_t e = sel ? RGB(255, 170, 220) : RGB(110, 225, 255);
    int c = 4;
    hline(x + c, y, w - 2 * c, e); hline(x + c, y + h - 1, w - 2 * c, e);
    vline(x, y + c, h - 2 * c, e); vline(x + w - 1, y + c, h - 2 * c, e);
    for (int i = 0; i < c; i++) {   /* the cut corners */
        px(x + c - i, y + i, e); px(x + w - 1 - c + i, y + i, e);
        px(x + c - i, y + h - 1 - i, e); px(x + w - 1 - c + i, y + h - 1 - i, e);
    }
    blend(x + c, y - 1, w - 2 * c, 1, e, 70); blend(x + c, y + h, w - 2 * c, 1, e, 70);   /* glow */
    blend(x - 1, y + c, 1, h - 2 * c, e, 70); blend(x + w, y + c, 1, h - 2 * c, e, 70);
    hline(x + c, y + 1, w - 2 * c, sel ? RGB(255, 120, 190) : RGB(40, 110, 170));   /* inner line */
}
/* Decode's title: a slanted metal band with a cyan plate */
static void banner_dec(int x, int y, int w, const char *title) {
    for (int j = 0; j < 20; j++) {
        int s = j / 2;
        rect(x + s, y + j, w - 10, 1, mix565(RGB(150, 160, 175), RGB(40, 48, 60), j * 13));
        rect(x + 6 + s, y + j, w - 30, 1, mix565(RGB(60, 210, 240), RGB(10, 110, 170), j * 13));
    }
    hline(x, y, w - 10, RGB(220, 230, 240));
    text(x + 18, y + 4, title, RGB(255, 255, 255));
}
/* the PS1 window, livelier: a soft gradient and a lit edge */
static void box_alive(int x, int y, int w, int h, int sel) {
    uint16_t top = sel ? RGB(70, 140, 210) : RGB(30, 60, 110), bot = sel ? RGB(30, 80, 150) : RGB(10, 24, 56);
    for (int j = 0; j < h; j += 2) shade34(x, y + j, w, h - j < 2 ? 1 : 2, mix565(top, bot, h > 1 ? j * 256 / (h - 1) : 0));
    hline(x, y, w, C_EDGE); hline(x, y + h - 1, w, C_EDGE); vline(x, y, h, C_EDGE); vline(x + w - 1, y, h, C_EDGE);
    hline(x + 1, y + 1, w - 2, RGB(200, 240, 255)); 
    hline(x + 1, y + h - 2, w - 2, C_EDGE2); vline(x + 1, y + 1, h - 2, C_EDGE2); vline(x + w - 2, y + 1, h - 2, C_EDGE2);
}
/* a coloured button, as the PS1 menus: light edge on top and left, dark below; lit = lighter, yellow inside */
static void tile_col(int x, int y, int w, int h, uint16_t top, uint16_t bot, int lit) {
    if (lit) { top = mix565(top, RGB(255, 255, 255), 110); bot = mix565(bot, RGB(255, 255, 255), 60); }
    vgrad(x + 1, y + 1, w - 2, h - 2, top, bot);
    hline(x, y, w, RGB(250, 250, 250)); vline(x, y, h, RGB(250, 250, 250));
    hline(x, y + h - 1, w, C_SHADOW); vline(x + w - 1, y, h, C_SHADOW);
    if (lit) { hline(x + 1, y + 1, w - 2, C_YELLOW); hline(x + 1, y + h - 2, w - 2, C_YELLOW); vline(x + 1, y + 1, h - 2, C_YELLOW); vline(x + w - 2, y + 1, h - 2, C_YELLOW); }
}
static void box(int x, int y, int w, int h) {
    if (look == 1 || look == 3) frame_dec(x, y, w, h, 0); else if (look == 2) box_alive(x, y, w, h, 0); else box_ps1(x, y, w, h);
}
static void box_lit(int x, int y, int w, int h) {
    if (look == 1 || look == 3) frame_dec(x, y, w, h, 1); else if (look == 2) box_alive(x, y, w, h, 1); else box_lit_ps1(x, y, w, h);
}
/* ================= the triangle menu's orders, with a touch =================
 * Like Re:Digitize Decode, the bottom screen has the menu's orders at hand: INV., MIMOS, REÑIR, DORMIR, PERFIL,
 * PESCA. A touch does what the game does: it opens the triangle menu (as the triangle button), puts the cursor on
 * the option and confirms it. All of it happens in PadRead (the game's own frame), never from here. */
typedef struct { int16_t x, y, unknown; int8_t disabled, clutY; uint8_t width, height, texX, texY; } PMenuSprite;
extern PMenuSprite MENU_OPTIONS[8];
extern int32_t IS_IN_MENU, TRIANGLE_MENU_STATE, IS_SCRIPT_PAUSED, MONEY;
extern int8_t TAMER_STATE;
extern int16_t DAY, HOUR, MINUTE;
int32_t getFishingAvailability(void);
static volatile int act_opt;
static void run_option(int opt) { act_opt = opt; playSound(0, 3); }
static int option_off(int opt) {   /* as the game greys them */
    if (opt == 6) return !(PARTNER_PARA.condition & 1);   /* sleep: only when sleepy */
    if (opt == 7) return getFishingAvailability() != 2;    /* fishing: with the rod, where there is water */
    return 0;
}
/* act_opt: the menu's option to run (1 INV., 3 PERFIL, 4 MIMOS, 5 REÑIR, 6 DORMIR, 7 PESCA) */
/* the order runs straight away, as the game would run it from its menu, but without showing the menu: what the
 * triangle does when it opens it (tamerTickWalkingState) and then what the option does (handleGameMenuSelection).
 * INV. and PERFIL open their own window; when it closes, back to walking (not to the menu): port_menu_direct, see
 * tools_patch_src.py (inventory.c, game_menu.c) */
int port_menu_direct;
extern TamerEntity TAMER_ENTITY;
extern VECTOR STORED_TAMER_POS;
extern UIBoxData UI_BOX_DATA[6];
extern int32_t IS_INVENTORY_INITIALIZED;   /* the items box is open (inventory.c) */
void tamerSetState(int state);
void unsetCameraFollowPlayer(void);
void setCameraFollowPlayer(void);
void stopGameTime(void);
void startGameTime(void);
void setPartnerIdling(void);
void partnerSetState(int state);
void addGameMenu(void);
void drawInventoryText(void);
void initializeFishing(void);
void closeTriangleMenu(void);
void port_menu_back_to_field(void) {   /* as cancelling the menu (tickGameMenu) */
    port_menu_direct = 0;
    closeTriangleMenu();
    tamerSetState(0);
    setCameraFollowPlayer();
    IS_IN_MENU = 0;
    startGameTime();
}
static int hold_on;   /* moving the bottom menu with the buttons: the game waits (port_panel_hold) */
static uint16_t act_step(void) {   /* in PadRead, the game's own frame */
    int opt = act_opt;
    act_opt = 0;
    hold_on = 0;   /* (the game goes on, to do it: praising, scolding...; moving the menu again stops it) */
    if (IS_IN_MENU || GAME_STATE != 0 || TAMER_STATE != 0 || IS_SCRIPT_PAUSED != 1 || UI_BOX_DATA[0].state == 1 || UI_BOX_DATA[0].frame != 0 || option_off(opt))
        return 0;   /* only where the triangle would open the menu */
    tamerSetState(1);
    startAnimation(&TAMER_ENTITY.entity, 0);
    unsetCameraFollowPlayer();
    STORED_TAMER_POS = TAMER_ENTITY.entity.posData->location;
    IS_IN_MENU = 1;
    stopGameTime();
    setPartnerIdling();
    switch (opt) {
    case 1: addGameMenu(); drawInventoryText(); TRIANGLE_MENU_STATE = 2; port_menu_direct = 1; break;
    case 3: addGameMenu(); TRIANGLE_MENU_STATE = 5; port_menu_direct = 1; break;
    case 4: partnerSetState(0xf); IS_IN_MENU = 0; startGameTime(); break;   /* MIMOS */
    case 5: partnerSetState(4); IS_IN_MENU = 0; startGameTime(); break;     /* REÑIR */
    case 6: partnerSetState(3); IS_IN_MENU = 0; startGameTime(); break;     /* DORMIR */
    case 7: setCameraFollowPlayer(); initializeFishing(); tamerSetState(0xb); IS_IN_MENU = 0; break;
    default: tamerSetState(0); setCameraFollowPlayer(); IS_IN_MENU = 0; startGameTime(); break;
    }
    return 0;
}
/* the menu's pictures (BI_IN 896,256; its colours at 256, 508/509) and its words (INV., MIMOS...) */
static const uint8_t OPT_UV[8][3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0x28, 0, 1 }, { 0, 0x14, 0 }, { 0x28, 0x14, 1 }, { 0, 0x28, 1 }, { 0x28, 0x28, 1 }, { 0x50, 0, 1 } };
static const uint8_t OPT_LABEL[8][3] = { { 0, 0, 0 }, { 0x50, 0xd3, 0x18 }, { 0x50, 0xda, 0x1c }, { 0x50, 0xe1, 0x1c }, { 0x6c, 0xd3, 0x14 }, { 0x6c, 0xda, 0x14 }, { 0x6c, 0xe1, 0x14 }, { 0x50, 0xe8, 0x14 } };
static void opt_icon(int opt, int x, int y, int scale, int lit) {
    spr_s(896, 256, 0, OPT_UV[opt][0] + (lit ? 0x14 : 0), 0xc0 + OPT_UV[opt][1], 20, 20, 256, 508 + OPT_UV[opt][2], x, y, 20 * scale, 20 * scale);
}
static void opt_label(int opt, int cx, int y) {   /* centred on cx, with a dark edge so it reads over the picture */
    int w = OPT_LABEL[opt][2], x = cx - w / 2;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (dx || dy) spr_sil(896, 256, OPT_LABEL[opt][0], OPT_LABEL[opt][1], w, 7, 256, 509, x + dx, y + dy, w, 7, C_SHADOW);
    spr(896, 256, OPT_LABEL[opt][0], OPT_LABEL[opt][1], w, 7, 256, 509, x, y);
}

uint16_t port_panel_buttons(void);
/* ================= the buttons on the bottom screen (as in Pokémon) =================
 * The triangle no longer opens the game's menu: it gives the buttons to the bottom screen. The cross pad moves a
 * yellow frame between what can be touched, the circle touches it, the cross (or the triangle) gives the buttons
 * back to the game. In battle the same, with the orders. What can be touched is listed while drawing (focus_add);
 * PadRead (the game's frame) moves the frame and asks for the touch, which happens where touches happen. */
#define NFOC 40
static struct { int16_t x, y, w, h, id; } foc[NFOC], foc_next[NFOC];
static int nfoc, nfoc_next;
static volatile int focus_on, focus_cur, focus_poke, focus_click, focus_screen = -1;
static void focus_add(int x, int y, int w, int h, int id) {
    if (nfoc_next < NFOC) { foc_next[nfoc_next].x = (int16_t)x; foc_next[nfoc_next].y = (int16_t)y; foc_next[nfoc_next].w = (int16_t)w; foc_next[nfoc_next].h = (int16_t)h; foc_next[nfoc_next].id = (int16_t)id; nfoc_next++; }
}
static int focus_id(void) { return focus_on && focus_cur < nfoc ? foc[focus_cur].id : -1; }
static void focus_move(int dx, int dy) {   /* to the nearest one that way */
    if (nfoc <= 0) return;
    if (focus_cur >= nfoc) focus_cur = 0;
    int cx = foc[focus_cur].x + foc[focus_cur].w / 2, cy = foc[focus_cur].y + foc[focus_cur].h / 2, best = -1, bs = 1 << 30;
    for (int i = 0; i < nfoc; i++) {
        if (i == focus_cur) continue;
        int ex = foc[i].x + foc[i].w / 2 - cx, ey = foc[i].y + foc[i].h / 2 - cy;
        int along = dx ? ex * dx : ey * dy, side = dx ? abs(ey) : abs(ex);
        if (along <= 0 || side > along * 2 + 8) continue;
        int sc = along + side * 2;
        if (sc < bs) { bs = sc; best = i; }
    }
    if (best >= 0) { focus_cur = best; playSound(0, 2); }
    focus_poke = 1;
}
static int field_free(void) {   /* where the triangle would open the game's menu */
    return GAME_STATE == 0 && TAMER_STATE == 0 && IS_SCRIPT_PAUSED == 1 && !IS_IN_MENU && UI_BOX_DATA[0].state != 1 && UI_BOX_DATA[0].frame == 0;
}
/* PadRead (shim/psyq/libetc.c): the buttons the game sees */
#define PAD_UP 0x1000
#define PAD_RIGHT 0x2000
#define PAD_DOWN 0x4000
#define PAD_LEFT 0x8000
static volatile int focus_auto;   /* turned on by the battle (not by the triangle) */
static void battle_follow(void) {   /* the game's menu on top follows the frame */
    CombatData *cd = COMBAT_DATA_PTR;
    int id = focus_cur < nfoc ? foc[focus_cur].id : -1;
    if (cd && id >= 40 && id < 50) cd->player.hoveredCommand[0] = (int8_t)(id - 40);
}
uint32_t port_panel_pad(uint32_t raw) {
    static uint32_t prev;
    uint32_t edge = raw & ~prev;
    prev = raw;
    uint32_t inj = port_panel_buttons();
    if (GAME_STATE == 1) {   /* battle: the cross pad and the circle are the bottom menu's, always */
        if (IS_INVENTORY_INITIALIZED == 1 || UI_BOX_DATA[0].state != 0 || UI_BOX_DATA[0].frame != 0) return raw | inj;   /* (but the items box, opened with the triangle, takes them) */
        if (!focus_on) { focus_on = 1; focus_auto = 1; focus_cur = 0; focus_poke = 1; }
        if (edge & PAD_UP) { focus_move(0, -1); battle_follow(); }
        else if (edge & PAD_DOWN) { focus_move(0, 1); battle_follow(); }
        else if (edge & PAD_LEFT) { focus_move(-1, 0); battle_follow(); }
        else if (edge & PAD_RIGHT) { focus_move(1, 0); battle_follow(); }
        else if (edge & 0x20) focus_click = 1;
        /* (L1/R1 turned the menu on top: kept from the game, except while the finisher charges, which is L1/R1
         * pressed fast: BTL_tickFinisherChargeup) */
        uint32_t keep = 0xF000 | 0x20 | (COMBAT_DATA_PTR->player.remainingChargeupTime[0] > 0 ? 0 : 0x0C);
        return (raw & ~keep) | inj;
    }
    if (focus_auto) { focus_auto = 0; focus_on = 0; focus_poke = 1; }   /* the battle is over */
    int field = field_free();
    if (!focus_on) {
        if ((edge & 0x10) && field) { focus_on = 1; focus_poke = 1; hold_on = 1; playSound(0, 3); }
        if (field) raw &= ~0x10u;   /* the game's menu does not open any more */
        return raw | inj;
    }
    int stay = GAME_STATE == 0 && !IS_IN_MENU && IS_SCRIPT_PAUSED == 1;   /* (the tamer may be praising: it stays) */
    if (!stay) { focus_on = 0; focus_poke = 1; return raw | inj; }   /* a menu, a talk: they take the buttons */
    if (edge & (0x10 | 0x40)) { focus_on = 0; focus_poke = 1; playSound(0, 4); }
    else if (edge & PAD_UP) { focus_move(0, -1); hold_on = 1; }
    else if (edge & PAD_DOWN) { focus_move(0, 1); hold_on = 1; }
    else if (edge & PAD_LEFT) { focus_move(-1, 0); hold_on = 1; }
    else if (edge & PAD_RIGHT) { focus_move(1, 0); hold_on = 1; }
    else if (edge & 0x20) focus_click = 1;
    return (raw & ~(uint32_t)(0xF000 | 0x10 | 0x20 | 0x40 | 0x80 | 0x0F)) | inj;   /* START and SELECT still reach the game */
}
/* the game waits while the bottom menu is moved with the buttons outside battle: the world stands still (time,
 * Digimon, sound effects), without the game's pause sign; PadRead (shim/psyq/libetc.c) keeps the refresh going
 * (picture, panel, buttons) until it ends: the menu closed, a talk or menu, or an option chosen */
int port_panel_hold(void) {
    return hold_on && focus_on && !focus_auto && !act_opt && GAME_STATE == 0 && !IS_IN_MENU && IS_SCRIPT_PAUSED == 1;
}

/* ================= screens, as Re:Digitize Decode ================= */
enum { S_HOME, S_DIGIVICE, S_DATOS, S_TECNICAS, S_EVO, S_INFO, NSCREENS };
static int screen;
static uint32_t lit_until; static int lit_what;   /* a touched button stays lit a moment */
static void touched(int what) { lit_what = what; lit_until = port_vsync_count + 12; }
static int is_lit(int what) { return lit_what == what && (int32_t)(port_vsync_count - lit_until) < 0; }
/* the bar on top of a screen: its name, and "Volver" to the Digivice */
static void header(const char *title) {
    if (look == 1) banner_dec(2, 2, 236, title);
    else { box(2, 1, 238, 22); text(10, 6, title, C_YELLOW); }
    if (is_lit(100)) box_lit(244, 1, 74, 22); else box(244, 1, 74, 22);
    text_c(281, 6, "Volver", C_TEXT);
}
/* home: the day and the bits on top, the menu's orders on the left, the map */
#define QB_H 47
static const uint8_t QUICK[5] = { 2, 1, 4, 5, 6 };   /* DIGIMON (the Digivice), INV., MIMOS, REÑIR, DORMIR */
static const uint16_t QCOL[5][2] = { { RGB(90, 150, 230), RGB(30, 60, 140) }, { RGB(240, 110, 90), RGB(140, 40, 40) }, { RGB(250, 210, 80), RGB(170, 110, 20) }, { RGB(190, 120, 240), RGB(90, 40, 140) }, { RGB(110, 210, 140), RGB(30, 110, 70) } };
static void home(void) {
    if (look == 1) {   /* Decode: a metal band with a cyan plate */
        vgrad(58, 1, 260, 22, RGB(170, 180, 195), RGB(50, 58, 72));
        for (int j = 0; j < 18; j++) rect(62 + j / 3, 3 + j, 150, 1, mix565(RGB(40, 200, 240), RGB(8, 90, 160), j * 14));
        hline(58, 1, 260, RGB(230, 236, 245));
    } else box(58, 1, 260, 22);
    {
        char s[40] = "Día ";
        cat_num(s, DAY + 1);
        strcat(s, "   ");
        if (HOUR < 10) strcat(s, "0");
        cat_num(s, HOUR); strcat(s, ":");
        if (MINUTE < 10) strcat(s, "0");
        cat_num(s, MINUTE);
        text(66, 6, s, C_TEXT);
        s[0] = 0; cat_num(s, MONEY); strcat(s, " Bits");
        text_r(310, 6, s, C_YELLOW);
    }
    for (int i = 0; i < 5; i++) {
        int opt = QUICK[i], y = 1 + i * QB_H, off = act_opt ? 1 : option_off(opt), lit = is_lit(10 + i) || (act_opt && act_opt == opt);
        if (look == 2 && !lit) {   /* PS1 with more life: each order its colour */
            vgrad(3, y + 1, 51, QB_H - 4, QCOL[i][0], QCOL[i][1]);
            hline(2, y, 53, RGB(250, 250, 250)); hline(2, y + QB_H - 3, 53, C_SHADOW); vline(2, y, QB_H - 2, RGB(250, 250, 250)); vline(54, y, QB_H - 2, C_SHADOW);
        } else if (look == 1 && !lit) {   /* Decode: a dark rounded square, lighter on top, a strip for the word */
            frame_dec(2, y, 53, QB_H - 2, 0);
            vgrad(4, y + 2, 49, 18, RGB(50, 110, 190), RGB(14, 40, 90));
            rect(4, y + QB_H - 15, 49, 11, RGB(4, 14, 36));
        } else if (lit) box_lit(2, y, 53, QB_H - 2); else box(2, y, 53, QB_H - 2);
        opt_icon(opt, 9, y + 1, 2, lit && PLAYTIME_FRAMES % 10 < 5);
        if (off && !(act_opt == opt)) blend(4, y + 2, 49, QB_H - 6, RGB(16, 30, 52), 150);
        opt_label(opt, 28, y + QB_H - 12);
        focus_add(2, y, 53, QB_H - 2, 10 + i);
    }
    MX = 58; MY = 25; MW = 260; MH = 213;
    tab_map();
    MX = 2; MY = 25; MW = 316; MH = 213;
    for (int j = 0; j < map_nhit; j++) focus_add(map_hits[j][1] - 7, map_hits[j][2] - 7, 14, 14, 300 + j);   /* the exits and Digimon of the map */
}
static void home_touch(int x, int y) {
    if (x < 56) {
        int i = (y - 1) / QB_H;
        if (i < 0 || i > 4) return;
        touched(10 + i);
        if (i == 0) { screen = S_DIGIVICE; playSound(0, 3); return; }
        if (option_off(QUICK[i])) { playSound(0, 4); return; }
        run_option(QUICK[i]);
        return;
    }
    if (y >= 25) { MX = 58; MY = 25; MW = 260; MH = 213; map_touch(x, y); MX = 2; MY = 25; MW = 316; MH = 213; }
}
/* the Digivice: the partner's screens and the rest of the menu, in a grid */
#define DV_N 6
static const char *const DV_NAME[DV_N] = { "Datos", "Técnicas", "Evolución", "Perfil", "Pesca", "Info" };
static const char *const DV_HELP[DV_N] = { "El estado de tu compañero.", "Las técnicas que usa en combate.", "En qué puede convertirse.", "Tu perfil de domador (arriba).", "Pescar (con la caña, junto al agua).", "Datos del port." };
static int dv_last;
static void dv_tile(int i, int x, int y, int w, int h) {
    int off = (i == 3 && option_off(3)) || (i == 4 && option_off(7));
    static const uint16_t DV_COL[DV_N][2] = { { RGB(90, 150, 230), RGB(30, 60, 140) }, { RGB(245, 140, 205), RGB(140, 40, 110) }, { RGB(110, 210, 140), RGB(30, 110, 70) },
                                             { RGB(250, 170, 80), RGB(160, 80, 20) }, { RGB(100, 215, 225), RGB(20, 100, 120) }, { RGB(150, 160, 180), RGB(56, 62, 80) } };
    tile_col(x, y, w, h, DV_COL[i][0], DV_COL[i][1], is_lit(20 + i));
    int cx = x + w / 2 - 20, cy = y + 8;
    switch (i) {
    case 0: {   /* the partner's portrait */
        int u, v, row;
        if (partner_ok() && assets_state == 1 && portrait_of(&PARTNER_ENTITY.digimonEntity.entity, &u, &v, &row)) {
            static uint16_t pic[256], big[32 * 32];
            sprite16(pic, 512, 256, u + sheet_frame(), v, 112, 488 + row);
            for (int j = 0; j < 32; j++) for (int k = 0; k < 32; k++) big[j * 32 + k] = pic[(j / 2) * 16 + k / 2];
            outlined(big, 32, 32, x + w / 2 - 16, y + 12);
        }
        break;
    }
    case 1: btl(0, 0x9d, 48, 15, 492, x + w / 2 - 24, y + 20); break;   /* FINISH!! */
    case 2: {   /* where it can go: the partner and, dark, what comes next */
        int u, v, row, ty = partner_ok() ? PARTNER_ENTITY.digimonEntity.entity.type : -1;
        if (ty >= 1 && ty <= 62 && assets_state == 1) {
            const PEvoPath *pth = &EVOLUTION_PATHS[ty - 1];
            if (portrait_direct(ty, &u, &v, &row)) { static uint16_t pic[256]; sprite16(pic, 512, 256, u, v, 112, 488 + row); outlined(pic, 16, 16, x + w / 2 - 30, y + 20); }
            arrow(x + w / 2, y + 28, 0, C_EDGE);
            for (int k = 0; k < 6; k++)
                if (pth->to[k] > 0 && portrait_direct(pth->to[k], &u, &v, &row)) { spr_sil(512, 256, u, v, 16, 16, 112, 488 + row, x + w / 2 + 12, y + 18, 20, 20, RGB(70, 96, 130)); break; }
        }
        break;
    }
    case 3: opt_icon(3, cx, cy, 2, 0); break;
    case 4: opt_icon(7, cx, cy, 2, 0); break;
    default: spr_s(896, 256, 0, 0x32, 0x80, 40, 40, 256, 493, cx, cy, 40, 40); break;   /* the game's ring */
    }
    if (off) blend(x + 1, y + 1, w - 2, h - 2, RGB(30, 36, 48), 170);
    {   /* its name, with a dark edge */
        int tw = text_width(DV_NAME[i]), tx = x + w - 8 - tw, ty = y + h - 17;
        for (int d = -1; d <= 1; d += 2) { text(tx + d, ty, DV_NAME[i], C_SHADOW); text(tx, ty + d, DV_NAME[i], C_SHADOW); }
        text(tx, ty, DV_NAME[i], off ? C_GREY : C_TEXT);
    }
}
static void digivice(void) {
    if (look == 1) banner_dec(2, 2, 236, "Digivice");
    else { box(2, 1, 238, 22); text(10, 6, "Digivice", C_YELLOW); }
    if (is_lit(100)) box_lit(244, 1, 74, 22); else box(244, 1, 74, 22);
    text_c(281, 6, "Volver", C_TEXT);
    for (int i = 0; i < DV_N; i++) { dv_tile(i, 4 + (i % 3) * 105, 27 + (i / 3) * 88, 102, 84); focus_add(4 + (i % 3) * 105, 27 + (i / 3) * 88, 102, 84, 20 + i); }
    focus_add(244, 1, 74, 22, 100);
    box(2, 205, 316, 33);
    { int f = focus_id(); if (f >= 20 && f < 20 + DV_N) dv_last = f - 20; }
    text(10, 214, DV_HELP[dv_last], C_GREY);
}
static void digivice_touch(int x, int y) {
    if (y < 24) { if (x >= 244) { touched(100); screen = S_HOME; playSound(0, 4); } return; }
    if (y < 27 || y >= 203) return;
    int i = (x - 4) / 105 + ((y - 27) / 88) * 3;
    if (i < 0 || i >= DV_N) return;
    touched(20 + i); dv_last = i;
    switch (i) {
    case 0: screen = S_DATOS; fig_refresh(); playSound(0, 3); break;
    case 1: screen = S_TECNICAS; sel_slot = -1; playSound(0, 3); break;
    case 2: screen = S_EVO; evo_sel = -1; playSound(0, 3); break;
    case 3: if (!option_off(3)) { run_option(3); screen = S_HOME; } else playSound(0, 4); break;
    case 4: if (!option_off(7)) { run_option(7); screen = S_HOME; } else playSound(0, 4); break;
    default: screen = S_INFO; playSound(0, 3); break;
    }
}

/* ================= battle ================= */
static int inject_buttons;   /* a button "pressed" by a touch: PadRead (shim/psyq/libetc.c) adds it for a moment */
static uint32_t inject_until;
uint16_t port_panel_buttons(void) {
    uint16_t b = (int32_t)(port_vsync_count - inject_until) < 0 ? (uint16_t)inject_buttons : 0;
    if (act_opt) b |= act_step();
    return b;
}
static void press(int buttons) { inject_buttons = buttons; inject_until = port_vsync_count + 4; }   /* > one game frame */

static const char *cmd_name(int cmd, char *buf) {   /* SJIS from the game, or NULL and our label in buf */
    int type = PARTNER_ENTITY.digimonEntity.entity.type;
    if (cmd == 0xb) { int f = finisher_of(type); return f >= 0 ? MOVE_NAMES[f] : NULL; }
    if (cmd >= 8 && cmd <= 10) {
        int t = entityGetTechFromAnim(ENTITY_TABLE[1], PARTNER_ENTITY.digimonEntity.stats.base.moves[cmd - 8]);
        return t >= 0 && t < 0x79 ? MOVE_NAMES[t] : NULL;
    }
    if (cmd >= 1 && cmd <= 7 && BTL_COMMAND_NAMES[cmd - 1]) return BTL_COMMAND_NAMES[cmd - 1];
    strcpy(buf, "?");
    return NULL;
}
/* a name of the game in up to three lines (cut at its spaces), centred on cx, the block centred on cy */
static void text_sjis_wrap(int cx, int cy, const char *s, uint16_t c, int maxw) {
    const uint8_t *line[3], *end[3];
    int n = 0, w = 0, a = adv();
    const uint8_t *p = (const uint8_t *)s, *ls = NULL, *lastsp = NULL;
    while (p && *p && n < 3) {
        if (*p < 0x80) { p++; continue; }
        if (!p[1]) break;
        if (!ls) { if (p[0] == 0x81 && p[1] == 0x40) { p += 2; continue; } ls = p; w = 0; lastsp = NULL; }
        int sp = p[0] == 0x81 && p[1] == 0x40;
        if (sp) lastsp = p;
        if (w + a > maxw && !sp) {   /* this letter does not fit: the line ends at the last space, or here */
            const uint8_t *e = lastsp ? lastsp : p;
            line[n] = ls; end[n] = e; n++;
            p = lastsp ? lastsp + 2 : p;
            ls = NULL;
            continue;
        }
        w += a; p += 2;
    }
    if (ls && n < 3) { line[n] = ls; end[n] = p; n++; }
    int y = cy - n * 13 / 2 + 1;
    for (int i = 0; i < n; i++, y += 13) {
        const uint8_t *e = end[i];
        while (e > line[i] && e[-2] == 0x81 && e[-1] == 0x40) e -= 2;   /* no spaces at the end */
        int k = 0;
        for (const uint8_t *q = line[i]; q < e; ) { if (*q < 0x80) { q++; continue; } k++; q += 2; }
        int x = cx - k * a / 2;
        for (const uint8_t *q = line[i]; q < e; ) {
            if (*q < 0x80) { q++; continue; }
            x += glyph(x, y, (uint16_t)(q[0] << 8 | q[1]), c);
            q += 2;
        }
    }
}
static void enemy_line(int x, int y, int entity, const FighterData *f) {
    if (entity <= 0 || entity >= 10 || !ENTITY_TABLE[entity]) return;
    DigimonEntity *e = (DigimonEntity *)ENTITY_TABLE[entity];
    int type = e->entity.type;
    if (type < 0 || type >= NUM_DIGIMON) return;
    int u, v, row;
    { static uint16_t pic[256]; (void)u; (void)v; (void)row; if (digi_pic(&e->entity, pic)) outlined(pic, 16, 16, x, y - 3); }
    uint16_t nc = !f ? C_TEXT : f->poisonTimer > 0 ? RGB(200, 120, 250) : f->confusionTimer > 0 ? RGB(250, 220, 90) : f->stunTimer > 0 ? RGB(250, 150, 70) : C_TEXT;
    text_sjis_max(x + 20, y - 4, DIGIMON_NAME(type), nc, 130);   /* in the colour of its state, if any */
    HP_BAR(x + 20, y + 11, 128, 7, e->stats.current.currentHP, e->stats.base.hp);
}
/* battle (the look of decode_02, which the user prefers): the partner and the enemies on top; the finisher card on
 * the left (the game's ring, a bar that fills, FINISH!! = the square) and Pausa (START); the orders in a 3x3 grid,
 * each a glossy button of its colour with the game's own picture of it (the battle menu's icons, 960,256) and its
 * name. The cross pad moves the frame on these (and the game's menu on top follows), the circle gives the order. */
#define GX 60
#define GY 80
#define GW 84
#define GH 52
static int fin_full(CombatData *cd) { return cd->fighter[0].finisherGoal > 0 && cd->fighter[0].finisherProgress >= cd->fighter[0].finisherGoal; }
static const uint16_t CMD_COL[12][2] = {   /* the colour of each order, near its picture's */
    { RGB(150, 160, 175), RGB(60, 66, 80) },
    { RGB(150, 160, 180), RGB(56, 62, 80) },    /* 1 Huir */
    { RGB(250, 140, 110), RGB(150, 40, 40) },   /* 2 A tope */
    { RGB(250, 220, 120), RGB(180, 120, 30) },  /* 3 Libre */
    { RGB(120, 180, 250), RGB(30, 70, 150) },   /* 4 Calma */
    { RGB(120, 220, 150), RGB(30, 110, 70) },   /* 5 Distancia */
    { RGB(190, 130, 240), RGB(90, 40, 140) },   /* 6 Defensa */
    { RGB(100, 215, 225), RGB(20, 100, 120) },  /* 7 Cambiar */
    { RGB(245, 140, 205), RGB(140, 40, 110) },  /* 8..10 techniques */
    { RGB(245, 140, 205), RGB(140, 40, 110) },
    { RGB(245, 140, 205), RGB(140, 40, 110) },
    { RGB(255, 230, 120), RGB(200, 120, 20) },
};
/* a glossy button: rounded corners, a light band on its upper half, a dark edge */
static void tile_gloss(int x, int y, int w, int h, uint16_t top, uint16_t bot, int lit) {
    if (lit) { top = mix565(top, RGB(255, 255, 255), 100); bot = mix565(bot, RGB(255, 255, 255), 50); }
    vgrad(x + 1, y + 1, w - 2, h - 2, top, bot);
    for (int j = 0; j < h / 2 - 2; j++) blend(x + 3, y + 2 + j, w - 6, 1, RGB(255, 255, 255), 70 - j * 100 / h);   /* the shine */
    uint16_t e = lit ? C_YELLOW : mix565(bot, RGB(0, 0, 0), 120);
    hline(x + 2, y, w - 4, e); hline(x + 2, y + h - 1, w - 4, e); vline(x, y + 2, h - 4, e); vline(x + w - 1, y + 2, h - 4, e);
    px(x + 1, y + 1, e); px(x + w - 2, y + 1, e); px(x + 1, y + h - 2, e); px(x + w - 2, y + h - 2, e);
    px(x, y, 0); px(x + w - 1, y, 0); px(x, y + h - 1, 0); px(x + w - 1, y + h - 1, 0);   /* (corners: the background shows) */
    hline(x + 2, y + 1, w - 4, mix565(top, RGB(255, 255, 255), 160));
}
static void cmd_icon(int cmd, int x, int y, int scale, int blink) {   /* BTL_setCommandIconUV */
    int u, v;
    if (cmd >= 8 && cmd <= 10) {
        int t = entityGetTechFromAnim(ENTITY_TABLE[1], PARTNER_ENTITY.digimonEntity.stats.base.moves[cmd - 8]);
        int eff = t >= 0 && t < 0x79 ? MOVE_DATA[t].special : 7;
        if (eff < 0 || eff > 6) return;
        u = eff * 0x20; v = 0xd0;
    } else if (cmd >= 1 && cmd <= 7) { u = (cmd - 1) * 0x20; v = 0xc0; }
    else return;
    spr_sil(960, 256, u, v, 16, 15, 272, 496, x + scale, y + scale, 16 * scale, 15 * scale, C_SHADOW);   /* its shadow */
    spr_s(960, 256, 0, u + (blink ? 0x10 : 0), v, 16, 15, 272, 496, x, y, 16 * scale, 15 * scale);
}
static void draw_battle(void) {
    CombatData *cd = COMBAT_DATA_PTR;
    DigimonEntity *d = &PARTNER_ENTITY.digimonEntity;
    box(2, 1, 316, 74);
    if (!cd || !partner_ok()) return;
    {   /* the partner: name, state, HP, MP */
        int x = text_sjis_max(8, 5, DIGIMON_NAME(d->entity.type), C_YELLOW, 140) + 6;
        FighterData *f0 = &cd->fighter[0];
        if (f0->poisonTimer > 0) x = text(x, 5, "Veneno", RGB(200, 120, 250)) + 6;
        if (f0->confusionTimer > 0) x = text(x, 5, "Confuso", RGB(250, 220, 90)) + 6;
        if (f0->stunTimer > 0) text(x, 5, "Aturdido", RGB(250, 150, 70));
        sys(0x93, 0x3a + 0x80, 0xb, 0xb, 0xb, 8, 24);
        HP_BAR(22, 25, 100, 7, d->stats.current.currentHP, d->stats.base.hp);
        num_r(156, 23, d->stats.current.currentHP, C_TEXT);
        sys(0x9e, 0x3a + 0x80, 0xb, 0xb, 0xb, 8, 40);
        MP_BAR(22, 41, 100, 7, d->stats.current.currentMP, d->stats.base.mp);
        num_r(156, 39, d->stats.current.currentMP, C_TEXT);
    }
    vline(162, 5, 66, C_EDGE2);
    {   /* the enemies */
        int y = 9;
        for (int i = 1; i < 4; i++) {
            int id = cd->player.entityIds[i];
            if (id == 0xFF || id == 0) continue;
            enemy_line(166, y, id, &cd->fighter[i]);
            y += 22;
        }
    }
    /* the orders (not the finisher: it has its card) */
    int n = cd->player.numCommands[0], k = 0;
    for (int i = 0; i < n && i < 10 && k < 9; i++) {
        int cmd = cd->player.availableCommands[0][i];
        if (cmd == 0xb) continue;
        int x = GX + (k % 3) * (GW + 2), y = GY + (k / 3) * (GH + 2);
        int cur = cd->player.currentCommand[0] == cmd, lit = cur || is_lit(40 + i);
        tile_gloss(x, y, GW, GH, CMD_COL[cmd < 12 ? cmd : 0][0], CMD_COL[cmd < 12 ? cmd : 0][1], lit);
        char lb[16];
        const char *nm = cmd_name(cmd, lb);
        int two = nm && sjis_width(nm) > GW - 6;
        if (two) cmd_icon(cmd, x + GW / 2 - 8, y + 3, 1, cur && PLAYTIME_FRAMES % 10 < 5);
        else cmd_icon(cmd, x + GW / 2 - 16, y + 3, 2, cur && PLAYTIME_FRAMES % 10 < 5);
        if (nm) {
            int cy = two ? y + 33 : y + 41;
            for (int dy = -1; dy <= 1; dy += 2) text_sjis_wrap(x + GW / 2, cy + dy, nm, C_SHADOW, GW - 6);
            for (int dx = -1; dx <= 1; dx += 2) text_sjis_wrap(x + GW / 2 + dx, cy, nm, C_SHADOW, GW - 6);
            text_sjis_wrap(x + GW / 2, cy, nm, C_TEXT, GW - 6);
        } else text_c(x + GW / 2, y + 36, lb, C_TEXT);
        focus_add(x, y, GW, GH, 40 + i);
        k++;
    }
    /* the finisher */
    FighterData *f = &cd->fighter[0];
    int goal = f->finisherGoal, prog = f->finisherProgress, full = fin_full(cd);
    tile_gloss(2, 80, 55, 120, full ? RGB(255, 220, 110) : RGB(120, 100, 70), full ? RGB(210, 110, 20) : RGB(60, 46, 30), is_lit(30));
    int ring = full ? 493 + (PLAYTIME_FRAMES / 4) % 3 : 493;
    spr_s(896, 256, 0, 0x32, 0x80, 40, 40, 256, ring, 9, 84, 40, 40);
    {
        int bh = 48, by = 128, fill = goal > 0 ? (prog > goal ? goal : prog) * bh / goal : 0;
        frame_bar(23, by, 12, bh);
        if (fill) bar_grad(23, by + bh - fill, 12, fill, 1, 1, RGB(255, 240, 120), RGB(255, 170, 30));
        for (int i = 1; i < 6; i++) hline(23, by + i * bh / 6, 12, C_SHADOW);
    }
    if (full && PLAYTIME_FRAMES % 20 < 14) btl(0x80, 0x88, 37, 9, 482, 11, 184);
    else btl(0, 0x9d, 48, 15, 492, 6, 181);
    focus_add(2, 80, 55, 120, 30);
    tile_gloss(2, 205, 55, 33, RGB(150, 160, 175), RGB(60, 66, 80), is_lit(31));
    { int tx = 29 - text_width("Pausa") / 2; text(tx + 1, 216, "Pausa", C_SHADOW); text(tx, 215, "Pausa", C_TEXT); }
    focus_add(2, 205, 55, 33, 31);
}
static void battle_touch(int x, int y) {
    CombatData *cd = COMBAT_DATA_PTR;
    if (!cd || GAME_STATE != 1 || y < 78) return;
    if (x < 58) {
        if (y >= 205) { touched(31); press(0x0800); return; }               /* Pausa: like START */
        if (fin_full(cd)) { touched(30); press(0x80); }                     /* the finisher: like the square */
        return;
    }
    int col = (x - GX) / (GW + 2), row = (y - GY) / (GH + 2);
    if (x < GX || col > 2 || row < 0 || row > 2) return;
    int want = row * 3 + col, n = cd->player.numCommands[0], k = 0;
    for (int i = 0; i < n && i < 10; i++) {
        int cmd = cd->player.availableCommands[0][i];
        if (cmd == 0xb) continue;
        if (k++ != want) continue;
        touched(40 + i);
        cd->player.hoveredCommand[0] = (int8_t)i;
        press(CONFIRM_BUTTON);
        return;
    }
}

/* ================= entry points ================= */
void panel_touch(int x, int y) {
    if (GAME_STATE == 1) { battle_touch(x, y); return; }
    switch (screen) {
    case S_HOME: home_touch(x, y); return;
    case S_DIGIVICE: digivice_touch(x, y); return;
    default: break;
    }
    if (y < 24) { if (x >= 244) { touched(100); screen = S_DIGIVICE; playSound(0, 4); } return; }
    if (screen == S_TECNICAS) moves_touch(x, y);
    if (screen == S_EVO) evo_touch(x, y);
}
/* from the 3DS's refresh (rt/main3ds.c): the circle "touches" where the frame is; 1 = draw again now */
int port_top_dim;   /* 0..256: the top screen darker while the bottom menu is used with the buttons (rt/gpu_hw.c) */
int panel_poll(void) {
    { int d = port_top_dim + (focus_on && !focus_auto ? 32 : -32); port_top_dim = d < 0 ? 0 : d > 256 ? 256 : d; }
    int r = focus_poke;
    focus_poke = 0;
    if (focus_click) {
        focus_click = 0;
        if (focus_on && focus_cur < nfoc) panel_touch(foc[focus_cur].x + foc[focus_cur].w / 2, foc[focus_cur].y + foc[focus_cur].h / 2);
        r = 1;
    }
    return r;
}
int panel_tab_count(void) { return NSCREENS; }
void panel_set_tab(int t) { screen = t; if (t == S_DATOS) fig_refresh(); }
int panel_get_tab(void) { return screen; }

/* draws the panel into buf (320x240 RGB565, by rows); 1 if it changed */
int panel_render(uint16_t *buf) {
    static uint16_t last[W * H];
    if (assets_state == 0) load_assets();
    fb = buf;
    if (look == 1 || look == 3) bg_decode();
    else if (look == 2 && assets_state == 1) bg_ps1_alive();
    else if (assets_state == 1) memcpy(fb, bg, sizeof last); else rect(0, 0, W, H, RGB(8, 16, 28));
    nfoc_next = 0;
    int scr = GAME_STATE == 1 ? 99 : screen;
    if (GAME_STATE == 1) draw_battle();
    else switch (screen) {
        case S_HOME: home(); break;
        case S_DIGIVICE: digivice(); break;
        case S_DATOS: header("Datos"); tab_data(); focus_add(244, 1, 74, 22, 100); break;
        case S_TECNICAS:
            header("Técnicas"); tab_moves();
            if (partner_ok()) {
                for (int k = 0; k < 3; k++) focus_add(6 + 104 * k, 29, 104, 20, 50 + k);
                build_tech_list(PARTNER_ENTITY.digimonEntity.entity.type);
                for (int k = 0; k < ntech; k++) focus_add(k % 2 ? 162 : 6, TECH_Y0 - 2 + (k / 2) * TECH_DY, 150, TECH_DY, 60 + k);
            }
            focus_add(244, 1, 74, 22, 100);
            break;
        case S_EVO:
            header("Evolución"); tab_evo();
            for (int k = 0; k < evo_nhit; k++) focus_add(evo_hit[k][1] - 2, evo_hit[k][2] - 2, PS + 4, PS + 4, 80 + k);
            focus_add(244, 1, 74, 22, 100);
            break;
        default: header("Info"); tab_info(); focus_add(244, 1, 74, 22, 100); break;
    }
    if (scr != focus_screen) {   /* a new screen: the frame on its first thing (in battle, on the order given) */
        focus_screen = scr; focus_cur = 0;
        if (scr == 99 && COMBAT_DATA_PTR)
            for (int k = 0; k < nfoc_next; k++) if (foc_next[k].id == 40 + COMBAT_DATA_PTR->player.hoveredCommand[0]) focus_cur = k;
    }
    memcpy(foc, foc_next, sizeof foc); nfoc = nfoc_next;
    if (focus_on && nfoc > 0) {   /* the yellow frame of the buttons */
        if (focus_cur >= nfoc) focus_cur = nfoc - 1;
        int x = foc[focus_cur].x - 2, y = foc[focus_cur].y - 2, w = foc[focus_cur].w + 4, h = foc[focus_cur].h + 4;
        uint16_t c = PLAYTIME_FRAMES % 12 < 8 ? C_YELLOW : RGB(255, 255, 255);
        for (int t = 0; t < 2; t++) { hline(x + t, y + t, w - 2 * t, c); hline(x + t, y + h - 1 - t, w - 2 * t, c); vline(x + t, y + t, h - 2 * t, c); vline(x + w - 1 - t, y + t, h - 2 * t, c); }
    }
    if (!memcmp(last, buf, sizeof last)) return 0;
    memcpy(last, buf, sizeof last);
    return 1;
}
int panel_in_battle(void) { return GAME_STATE == 1; }
