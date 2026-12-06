/* El dibujo con el chip gráfico de la 3DS (PICA200, con citro3d), en lugar de Unai (que dibuja con el procesador).
 *
 * gpulib sigue recibiendo los comandos de la GPU de la PS1; los de dibujo llegan acá (hw_do_cmd_list) y se
 * convierten en triángulos para el chip. Todo esto corre en el hilo de dibujo (núcleo 1, rt/gpu_thread.c).
 *
 * La VRAM de la PS1 (1024x512, 16 bits) existe dos veces:
 *   - gpu.vram, la del procesador: lo que el juego carga (LoadImage) y lee (StoreImage), y de donde salen las texturas;
 *   - "target", una textura 1024x512 RGBA5551 del chip, donde el chip dibuja y de donde sale la imagen a la pantalla.
 * Para no copiar todo, la VRAM se divide en bloques de 32x32 con un estado:
 *   CLEAN  las dos iguales;
 *   STALE  el juego cargó algo y el chip no lo tiene: se le sube (como un dibujo, en orden) antes de dibujar encima
 *          o de mostrarlo;
 *   DRAWN  el chip dibujó y gpu.vram no lo sabe: se copia de vuelta (esperando al chip) si algo lo lee: el juego, una
 *          textura o una carga parcial.
 *
 * Texturas: el chip no entiende las paletas de la PS1. Cada página de textura (256x256 texeles, por modo, paleta y
 * variante) se convierte a RGBA5551 en una caché; por bloques de 64x64 texeles, solo los que se usan. Lo que cambia
 * la VRAM invalida las entradas que la usan; si una entrada ya la usa un dibujo de este cuadro, se hace otra nueva.
 *
 * Semitransparencia de la PS1 (4 mezclas: promedio, suma, resta, suma de un cuarto): con la mezcla del chip. En los
 * dibujos con textura solo se mezclan los texeles con el bit STP: dos pasadas (lo opaco, después lo transparente).
 *
 * Orientación (medida en Azahar): en la memoria de una textura del chip la primera fila es la de abajo (t = 1 - fila/alto).
 * Por eso la fila v de la PS1 se escribe en la fila (alto - 1 - v), y lo dibujado en el destino queda igual. */
#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>
#include "gpu.h"
#include "gpu_hw_shbin.h"

void port_log(const char *fmt, ...);

/* ---------------------------------------------------------------- VRAM blocks */
#define BW 32
#define BH 32
#define NBX (1024 / BW)
#define NBY (512 / BH)
enum { CLEAN, STALE, DRAWN };
static uint8_t blk[NBY][NBX];
static uint8_t tex_src[NBY][NBX];       /* 1 if some cached texture (or its palette) reads this block: drawing there
                                           must invalidate it; elsewhere (the frame buffers) the check is skipped */

/* ---------------------------------------------------------------- chip state */
typedef struct { int16_t x, y; uint8_t r, g, b, a; int16_t u, v; } Vtx;
#define MAXV 60000
static Vtx *vbuf;                       /* linear memory, reset each frame */
static int vcount, vfirst;              /* vertices so far, first of the batch being built */
static C3D_Tex target;
static C3D_RenderTarget *rt_vram, *rt_top;
static DVLB_s *dvlb;
static shaderProgram_s prog;
static int u_proj, u_tc;
static C3D_Mtx proj_vram, proj_top;
static int in_frame, frame_no;
uint32_t hw_stat_draws, hw_stat_readbacks, hw_stat_uploads, hw_stat_texconv;
uint32_t hw_ticks_gpuwait, hw_ticks_texconv;   /* core 1 time waiting for the chip / converting textures */

/* the batch: draws with the same state go together */
typedef struct {
    int tex;            /* texture cache entry, -1 none */
    int raw;            /* texture without color modulation */
    int blend;          /* -1 opaque, 0..3 PS1 mix */
    int alpha_test;
    int sx0, sy0, sx1, sy1;   /* scissor (inclusive left/top, exclusive right/bottom) */
} State;
static State batch;

/* staging textures for uploads to the target: a ring of 32x32 RGBA5551 tiles in one texture per frame */
#define STG_W 1024
#define STG_H 256
static C3D_Tex stage;
static C3D_Tex movie;                   /* 24-bit pictures (the movies), converted by the CPU: 512x256 RGB565 */
static int movie_ok;
static int stage_used;                  /* tiles used this frame (32x32 each) */

/* ---------------------------------------------------------------- texture cache */
/* one entry per (page, palette, variant) the game uses: a field picture already uses ~45 and a battle 50 or more
 * (each Digimon, the effects, the HUD); with fewer entries than that, every picture evicts and converts again
 * (the battle with three enemies fell to 9 images/s). As many as fit, leaving memory for the rest */
#define NTEX_MAX 160
#define LINEAR_RESERVE (3u << 20)
enum { VAR_ALL, VAR_OPAQUE, VAR_SEMI };
typedef struct {
    int used;
    uint16_t tpage_x, tpage_y, mode, clut, var;
    uint16_t valid;                     /* 16 blocks of 64x64 texels */
    int last_frame;
    C3D_Tex tex;
    int touched;                        /* written by the CPU this frame: flush before drawing */
    int dead;                           /* invalidated while in use this frame: not found, not reused until the next */
    uint32_t clut_hash, blk_hash[16];   /* what each block was converted from: a load of the same data changes nothing */
} TexEntry;
static TexEntry texc[NTEX_MAX];
static int ntex;
int hw_tex_entries(void) { return ntex; }

/* ---------------------------------------------------------------- tiling (8x8 tiles, Morton order inside) */
static inline uint32_t morton(uint32_t x, uint32_t y) {
    return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2 | (y & 4) << 3;
}
static inline uint32_t tile_off(uint32_t x, uint32_t y, uint32_t w) {
    return ((y >> 3) * (w >> 3) + (x >> 3)) * 64 + morton(x & 7, y & 7);
}
static inline uint16_t ps1_to_5551(uint16_t c, int alpha) {
    return (uint16_t)((c & 31) << 11 | ((c >> 5) & 31) << 6 | ((c >> 10) & 31) << 1 | alpha);
}
static inline uint16_t c5551_to_ps1(uint16_t c) {
    return (uint16_t)(((c >> 11) & 31) | ((c >> 6) & 31) << 5 | ((c >> 1) & 31) << 10);
}

/* ---------------------------------------------------------------- frame handling */
static void flush_batch(void);
static int dbgn;
static void begin_frame(void) {
    if (in_frame) return;
    dbgn++;
    u64 t0 = svcGetSystemTick();
    /* no C3D_FRAME_SYNCDRAW: that one also waits for the next screen refresh (citro3d's 60 Hz pacing), and frames
     * begin several times per game picture (readbacks, full caches): it cost a third of this core. The game paces
     * itself (port_vsync); this only waits for the chip to finish the previous frame */
    C3D_FrameBegin(0);
    hw_ticks_gpuwait += (uint32_t)(svcGetSystemTick() - t0);
    in_frame = 1;
    vcount = vfirst = 0;
    stage_used = 0;
    frame_no++;
    C3D_FrameDrawOn(rt_vram);
    C3D_BindProgram(&prog);
    memset(&batch, 0, sizeof batch);
    batch.tex = -2;   /* forces the state to be set on the first draw */
}
/* submits everything and waits for the chip (after this the CPU can read the target) */
static void end_frame(int wait) {
    if (!in_frame) return;
    flush_batch();
    for (int i = 0; i < ntex; i++)
        if (texc[i].touched) { C3D_TexFlush(&texc[i].tex); texc[i].touched = 0; }
    if (stage_used) C3D_TexFlush(&stage);
    if (vcount) GSPGPU_FlushDataCache(vbuf, (u32)vcount * sizeof(Vtx));
    C3D_FrameEnd(0);
    in_frame = 0;
    if (wait) { u64 t0 = svcGetSystemTick(); C3D_FrameBegin(0); C3D_FrameEnd(0); hw_ticks_gpuwait += (uint32_t)(svcGetSystemTick() - t0); }
}

/* ---------------------------------------------------------------- readback / upload */
static void readback_block(int bx, int by) {
    const uint16_t *src = (const uint16_t *)target.data;
    for (int y = by * BH; y < by * BH + BH; y++) {
        uint16_t *d = &gpu.vram[y * 1024 + bx * BW];
        for (int x = 0; x < BW; x++) d[x] = c5551_to_ps1(src[tile_off((uint32_t)(bx * BW + x), (uint32_t)(511 - y), 1024)]) | (d[x] & 0x8000);
    }
    blk[by][bx] = CLEAN;
}
static int any_drawn(int x, int y, int w, int h) {
    for (int by = y / BH; by <= (y + h - 1) / BH; by++)
        for (int bx = x / BW; bx <= (x + w - 1) / BW; bx++)
            if (blk[by & (NBY - 1)][bx & (NBX - 1)] == DRAWN) return 1;
    return 0;
}
/* gpu.vram up to date in a rectangle (copies back what the chip drew there) */
void hw_sync_read(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0 || !any_drawn(x, y, w, h)) return;
    end_frame(1);
    GSPGPU_InvalidateDataCache(target.data, 1024 * 512 * 2);
    for (int by = y / BH; by <= (y + h - 1) / BH; by++)
        for (int bx = x / BW; bx <= (x + w - 1) / BW; bx++)
            if (blk[by & (NBY - 1)][bx & (NBX - 1)] == DRAWN) readback_block(bx & (NBX - 1), by & (NBY - 1));
    hw_stat_readbacks++;
}

static void invalidate_tex(int x, int y, int w, int h, int cpu);
/* the game wrote gpu.vram (a load, a copy): the chip does not have it yet */
void hw_cpu_wrote(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    for (int by = y / BH; by <= (y + h - 1) / BH; by++)
        for (int bx = x / BW; bx <= (x + w - 1) / BW; bx++) blk[by & (NBY - 1)][bx & (NBX - 1)] = STALE;
    invalidate_tex(x, y, w, h, 1);
}
/* before a load that covers part of a block the chip drew: bring the block back first */
void hw_before_write(int x, int y, int w, int h) { hw_sync_read(x, y, w, h); }

static void set_state(const State *s);
/* uploads a STALE block to the target: converted into the staging texture and drawn there as a quad */
static void push_block(int bx, int by) {
    if (stage_used >= (STG_W / 32) * (STG_H / 32)) { end_frame(1); begin_frame(); }
    int sx = (stage_used % (STG_W / 32)) * 32, sy = (stage_used / (STG_W / 32)) * 32;
    stage_used++;
    uint16_t *dst = (uint16_t *)stage.data;
    for (int y = 0; y < 32; y++) {
        const uint16_t *s = &gpu.vram[(by * BH + y) * 1024 + bx * BW];
        for (int x = 0; x < 32; x++) dst[tile_off((uint32_t)(sx + x), (uint32_t)(STG_H - 1 - (sy + y)), STG_W)] = ps1_to_5551(s[x], 1);
    }
    blk[by][bx] = CLEAN;
    hw_stat_uploads++;
    /* a quad with the staging texture, raw, opaque, no scissor */
    State st = { -3, 1, -1, 0, 0, 0, 1024, 512 };
    flush_batch();
    set_state(&st);
    C3D_TexBind(0, &stage);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / STG_W, 1.0f / STG_H, 0, 0);
    if (vcount + 6 > MAXV) { end_frame(0); begin_frame(); }
    int x0 = bx * BW, y0 = by * BH;
    Vtx q[6] = {
        { (int16_t)x0, (int16_t)y0, 255, 255, 255, 255, (int16_t)sx, (int16_t)sy },
        { (int16_t)(x0 + 32), (int16_t)y0, 255, 255, 255, 255, (int16_t)(sx + 32), (int16_t)sy },
        { (int16_t)x0, (int16_t)(y0 + 32), 255, 255, 255, 255, (int16_t)sx, (int16_t)(sy + 32) },
        { (int16_t)(x0 + 32), (int16_t)y0, 255, 255, 255, 255, (int16_t)(sx + 32), (int16_t)sy },
        { (int16_t)(x0 + 32), (int16_t)(y0 + 32), 255, 255, 255, 255, (int16_t)(sx + 32), (int16_t)(sy + 32) },
        { (int16_t)x0, (int16_t)(y0 + 32), 255, 255, 255, 255, (int16_t)sx, (int16_t)(sy + 32) },
    };
    memcpy(&vbuf[vcount], q, sizeof q);
    C3D_DrawArrays(GPU_TRIANGLES, vcount, 6);
    vcount += 6;
    vfirst = vcount;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / 256, 1.0f / 256, 0, 0);
    batch.tex = -2;   /* the next draw sets its state again */
}
/* before drawing in (or showing) a rectangle: STALE blocks go to the chip */
static void push_stale(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1024) x1 = 1024;
    if (y1 > 512) y1 = 512;
    for (int by = y0 / BH; by < (y1 + BH - 1) / BH; by++)
        for (int bx = x0 / BW; bx < (x1 + BW - 1) / BW; bx++)
            if (blk[by][bx] == STALE) push_block(bx, by);
}
static void mark_drawn(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1024) x1 = 1024;
    if (y1 > 512) y1 = 512;
    if (x0 >= x1 || y0 >= y1) return;
    int src = 0;
    for (int by = y0 / BH; by < (y1 + BH - 1) / BH; by++)
        for (int bx = x0 / BW; bx < (x1 + BW - 1) / BW; bx++) { blk[by][bx] = DRAWN; src |= tex_src[by][bx]; }
    if (src) invalidate_tex(x0, y0, x1 - x0, y1 - y0, 0);
}

/* ---------------------------------------------------------------- textures */
/* the VRAM a texture page reads: its pixels, and its palette row */
static void tex_area(const TexEntry *e, int *x, int *y, int *w) { *x = e->tpage_x; *y = e->tpage_y; *w = e->mode == 0 ? 64 : e->mode == 1 ? 128 : 256; }
/* hashes of what a texture reads in gpu.vram (its palette, one of its 64x64 texel blocks) */
static uint32_t hash_rect(int x, int y, int w, int h) {
    uint32_t hsh = 2166136261u;
    for (int j = 0; j < h; j++) {
        const uint16_t *r = &gpu.vram[((y + j) & 511) * 1024];
        for (int i = 0; i < w; i++) hsh = (hsh ^ r[(x + i) & 1023]) * 16777619u;
    }
    return hsh;
}
static uint32_t clut_hash_of(const TexEntry *e) {
    if (e->mode == 2) return 0;
    return hash_rect((e->clut & 0x3F) * 16, (e->clut >> 6) & 0x1FF, e->mode ? 256 : 16, 1);
}
static uint32_t blk_hash_of(const TexEntry *e, int b) {
    int scale = e->mode == 0 ? 4 : e->mode == 1 ? 2 : 1;
    return hash_rect(e->tpage_x + (b & 3) * 64 / scale, e->tpage_y + (b >> 2) * 64, 64 / scale, 64);
}
/* something wrote a rectangle of VRAM: the cached textures that read it are no longer valid. cpu: the write is in
 * gpu.vram (a load): when the data is the same as what was converted (games reload palettes and pictures every frame),
 * nothing changes; a drawing by the chip always invalidates */
static void invalidate_tex(int x, int y, int w, int h, int cpu) {
    for (int i = 0; i < ntex; i++) {
        TexEntry *e = &texc[i];
        if (!e->used) continue;
        int tx, ty, tw;
        tex_area(e, &tx, &ty, &tw);
        int hit_pix = x < tx + tw && x + w > tx && y < ty + 256 && y + h > ty;
        int cx = (e->clut & 0x3F) * 16, cy = (e->clut >> 6) & 0x1FF, cw = e->mode == 0 ? 16 : e->mode == 1 ? 256 : 0;
        int hit_clut = cw && x < cx + cw && x + w > cx && y <= cy && y + h > cy;
        if (!hit_pix && !hit_clut) continue;
        if (hit_clut && cpu && e->valid && clut_hash_of(e) == e->clut_hash) hit_clut = 0;
        uint16_t lose = 0;
        if (hit_pix) {   /* only the 64x64 texel blocks inside the changed rectangle */
            int scale = e->mode == 0 ? 4 : e->mode == 1 ? 2 : 1;
            for (int b = 0; b < 16; b++) {
                int bx = tx + (b & 3) * 64 / scale, by = ty + (b >> 2) * 64, bw = 64 / scale;
                if (!(e->valid & (1u << b))) continue;
                if (x < bx + bw && x + w > bx && y < by + 64 && y + h > by) {
                    if (cpu && blk_hash_of(e, b) == e->blk_hash[b]) continue;
                    lose |= (uint16_t)(1u << b);
                }
            }
        }
        if (!hit_clut && !lose) continue;
        if (e->last_frame == frame_no && in_frame) { e->dead = 1; continue; }   /* in use: a new entry will be made */
        if (hit_clut) e->valid = 0;
        else e->valid &= (uint16_t)~lose;
    }
}
static void convert_block(TexEntry *e, int b) {
    u64 t0 = svcGetSystemTick();
    uint16_t *dst = (uint16_t *)e->tex.data;
    int u0 = (b & 3) * 64, v0 = (b >> 2) * 64;
    const uint16_t *clut = &gpu.vram[((e->clut >> 6) & 0x1FF) * 1024 + (e->clut & 0x3F) * 16];
    for (int v = v0; v < v0 + 64; v++) {
        const uint16_t *row = &gpu.vram[((e->tpage_y + v) & 511) * 1024];
        for (int u = u0; u < u0 + 64; u++) {
            uint16_t c;
            if (e->mode == 0) c = clut[(row[(e->tpage_x + (u >> 2)) & 1023] >> ((u & 3) * 4)) & 15];
            else if (e->mode == 1) c = clut[(row[(e->tpage_x + (u >> 1)) & 1023] >> ((u & 1) * 8)) & 255];
            else c = row[(e->tpage_x + u) & 1023];
            int a = e->var == VAR_ALL ? c != 0 : e->var == VAR_OPAQUE ? (c != 0 && !(c & 0x8000)) : (c & 0x8000) != 0;
            dst[tile_off((uint32_t)u, (uint32_t)(255 - v), 256)] = ps1_to_5551(c, a);
        }
    }
    if (!e->valid) e->clut_hash = clut_hash_of(e);
    e->blk_hash[b] = blk_hash_of(e, b);
    e->valid |= (uint16_t)(1u << b);
    e->touched = 1;
    hw_stat_texconv++;
    hw_ticks_texconv += (uint32_t)(svcGetSystemTick() - t0);
}
/* the cache entry for a texture page, with the blocks that cover [u0,u1) x [v0,v1) converted */
static int get_tex(int tpage, int clut, int var, int u0, int v0, int u1, int v1) {
    int px = (tpage & 15) * 64, py = ((tpage >> 4) & 1) * 256, mode = (tpage >> 7) & 3;
    if (mode == 3) mode = 2;
    if (mode == 2) clut = 0;
    int found = -1, victim = -1;
    static int last = -1;   /* most textured primitives in a row use the same page */
    static int16_t recent[256];   /* and the rest are found by a small hash, not by looking through all the entries */
    unsigned slot = ((unsigned)px * 7u + (unsigned)py * 13u + (unsigned)mode * 3u + (unsigned)clut * 31u + (unsigned)var) & 255u;
    if (last >= 0) {
        TexEntry *e = &texc[last];
        if (e->used && !e->dead && e->tpage_x == px && e->tpage_y == py && e->mode == mode && e->clut == clut && e->var == var) found = last;
    }
    if (found < 0 && recent[slot] > 0) {
        TexEntry *e = &texc[recent[slot] - 1];
        if (e->used && !e->dead && e->tpage_x == px && e->tpage_y == py && e->mode == mode && e->clut == clut && e->var == var) found = recent[slot] - 1;
    }
    for (int i = 0; found < 0 && i < ntex; i++) {
        TexEntry *e = &texc[i];
        if (e->used && !e->dead && e->tpage_x == px && e->tpage_y == py && e->mode == mode && e->clut == clut && e->var == var) { found = i; break; }
        if (e->last_frame == frame_no && e->used) continue;   /* used by a draw of this frame */
        if (!e->used || e->dead) { if (victim < 0 || (texc[victim].used && !texc[victim].dead)) victim = i; }
        else if (victim < 0 || (texc[victim].used && !texc[victim].dead && e->last_frame < texc[victim].last_frame)) victim = i;
    }
    if (found < 0) {
        if (victim < 0) { end_frame(0); begin_frame(); return get_tex(tpage, clut, var, u0, v0, u1, v1); }   /* all in use this frame */
        TexEntry *e = &texc[victim];
        e->used = 1; e->tpage_x = (uint16_t)px; e->tpage_y = (uint16_t)py; e->mode = (uint16_t)mode; e->clut = (uint16_t)clut;
        e->var = (uint16_t)var; e->valid = 0; e->dead = 0;
        found = victim;
        int w = mode == 0 ? 64 : mode == 1 ? 128 : 256;   /* the blocks it reads */
        for (int by = py / BH; by < (py + 256) / BH && by < NBY; by++)
            for (int bx = px / BW; bx < (px + w + BW - 1) / BW; bx++) tex_src[by][bx & (NBX - 1)] = 1;
        if (mode < 2) {
            int cx = (clut & 0x3F) * 16, cy = (clut >> 6) & 0x1FF, cw = mode ? 256 : 16;
            for (int bx = cx / BW; bx < (cx + cw + BW - 1) / BW; bx++) tex_src[cy / BH][bx & (NBX - 1)] = 1;
        }
    }
    last = found;
    recent[slot] = (int16_t)(found + 1);
    TexEntry *e = &texc[found];
    /* what the texture reads must be in gpu.vram (the chip may have drawn there) */
    int tx, ty, tw;
    tex_area(e, &tx, &ty, &tw);
    if (u0 < 0) u0 = 0;
    if (v0 < 0) v0 = 0;
    if (u1 > 256) u1 = 256;
    if (v1 > 256) v1 = 256;
    if (u1 <= u0) u1 = u0 + 1;
    if (v1 <= v0) v1 = v0 + 1;
    for (int b = 0; b < 16; b++) {
        int bu = (b & 3) * 64, bv = (b >> 2) * 64;
        if (bu >= u1 || bu + 64 <= u0 || bv >= v1 || bv + 64 <= v0 || (e->valid & (1u << b))) continue;
        int scale = mode == 0 ? 4 : mode == 1 ? 2 : 1;
        if (any_drawn(tx + bu / scale, ty + bv, 64 / scale, 64) ||
            (mode < 2 && any_drawn((clut & 0x3F) * 16, (clut >> 6) & 0x1FF, mode ? 256 : 16, 1))) {
            hw_sync_read(tx + bu / scale, ty + bv, 64 / scale, 64);
            if (mode < 2) hw_sync_read((clut & 0x3F) * 16, (clut >> 6) & 0x1FF, mode ? 256 : 16, 1);
            if (!in_frame) begin_frame();
            if (e->dead) return get_tex(tpage, clut, var, u0, v0, u1, v1);
        }
        convert_block(e, b);
    }
    e->last_frame = frame_no;
    return found;
}

/* ---------------------------------------------------------------- state */
static void set_state(const State *s) {
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    if (s->tex == -1) {
        C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    } else if (s->raw) {
        C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    } else {   /* texel * color * 2 (PS1: color 128 = unchanged) */
        C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
        C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
    }
    C3D_AlphaTest(s->alpha_test, GPU_GREATER, 0);
    switch (s->blend) {
    case 0: C3D_BlendingColor(0x80808080); C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_ALPHA, GPU_ONE_MINUS_CONSTANT_ALPHA, GPU_ZERO, GPU_ONE); break;
    case 1: C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE); break;
    case 2: C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE); break;
    case 3: C3D_BlendingColor(0x40404040); C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE); break;
    default: C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO); break;
    }
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)s->sx0, (u32)s->sy0, (u32)s->sx1, (u32)s->sy1);
    if (s->tex >= 0) C3D_TexBind(0, &texc[s->tex].tex);
}
static void flush_batch(void) {
    if (vcount > vfirst) {
        C3D_DrawArrays(GPU_TRIANGLES, vfirst, vcount - vfirst);
        hw_stat_draws++;
    }
    vfirst = vcount;
}
/* starts (or continues) a batch with this state; room for n vertices */
static void use_state(const State *s, int n) {
    if (vcount + n > MAXV) { end_frame(0); begin_frame(); }
    if (memcmp(s, &batch, sizeof *s)) {
        flush_batch();
        set_state(s);
        batch = *s;
    }
}

/* ---------------------------------------------------------------- PS1 drawing state (E1..E6) */
static uint32_t e1, e3, e4, e5;
static int ofs_x, ofs_y, da_x0, da_y0, da_x1 = 1024, da_y1 = 512;
static void ex_reg(uint32_t w) {
    switch (w >> 24) {
    case 0xE1: e1 = w; break;
    case 0xE3: e3 = w; da_x0 = w & 0x3FF; da_y0 = (w >> 10) & 0x1FF; break;
    case 0xE4: e4 = w; da_x1 = (w & 0x3FF) + 1; da_y1 = ((w >> 10) & 0x1FF) + 1; break;
    case 0xE5: e5 = w; ofs_x = (int)((int32_t)(w << 21) >> 21); ofs_y = (int)((int32_t)(w << 10) >> 21); break;
    default: break;
    }
}

/* one primitive: n vertices (3 or 4), positions already with the offset */
typedef struct { int x, y, r, g, b, u, v; } PV;
static void emit(const PV *p, int n, int textured, int raw, int semi, int tpage, int clut) {
    int x0 = 4096, y0 = 4096, x1 = -4096, y1 = -4096, u0 = 256, v0 = 256, u1 = 0, v1 = 0;
    for (int i = 0; i < n; i++) {
        if (p[i].x < x0) x0 = p[i].x;
        if (p[i].x > x1) x1 = p[i].x;
        if (p[i].y < y0) y0 = p[i].y;
        if (p[i].y > y1) y1 = p[i].y;
        if (p[i].u < u0) u0 = p[i].u;
        if (p[i].u > u1) u1 = p[i].u;
        if (p[i].v < v0) v0 = p[i].v;
        if (p[i].v > v1) v1 = p[i].v;
    }
    if (x1 - x0 > 1023 || y1 - y0 > 511) return;   /* the PS1 GPU ignores these */
    int cx0 = x0 > da_x0 ? x0 : da_x0, cy0 = y0 > da_y0 ? y0 : da_y0;
    int cx1 = x1 + 1 < da_x1 ? x1 + 1 : da_x1, cy1 = y1 + 1 < da_y1 ? y1 + 1 : da_y1;
    if (cx0 >= cx1 || cy0 >= cy1) return;
    if (!in_frame) begin_frame();
    push_stale(cx0, cy0, cx1, cy1);
    int semi_mode = (int)((textured ? (unsigned)tpage : e1) >> 5) & 3;
    for (int pass = 0; pass < (textured && semi ? 2 : 1); pass++) {
        State s;
        memset(&s, 0, sizeof s);
        s.sx0 = da_x0; s.sy0 = da_y0; s.sx1 = da_x1; s.sy1 = da_y1;
        s.raw = raw;
        if (textured) {
            int var = !semi ? VAR_ALL : pass == 0 ? VAR_OPAQUE : VAR_SEMI;
            s.tex = get_tex(tpage, clut, var, u0, v0, u1 + 1, v1 + 1);
            s.alpha_test = 1;
            s.blend = semi && pass == 1 ? semi_mode : -1;
        } else {
            s.tex = -1;
            s.blend = semi ? semi_mode : -1;
        }
        use_state(&s, n == 4 ? 6 : 3);
        static const int tri4[6] = { 0, 1, 2, 1, 3, 2 };
        int cnt = n == 4 ? 6 : 3;
        for (int k = 0; k < cnt; k++) {
            const PV *q = &p[n == 4 ? tri4[k] : k];
            Vtx *o = &vbuf[vcount++];
            o->x = (int16_t)q->x; o->y = (int16_t)q->y;
            o->r = (uint8_t)q->r; o->g = (uint8_t)q->g; o->b = (uint8_t)q->b; o->a = 255;
            o->u = (int16_t)q->u; o->v = (int16_t)q->v;
        }
    }
    mark_drawn(cx0, cy0, cx1, cy1);
}

static inline int sx(uint32_t w) { return (int)((int32_t)(w << 21) >> 21); }
static inline int sy(uint32_t w) { return (int)((int32_t)(w << 5) >> 21); }

static void draw_poly(const uint32_t *c) {
    uint32_t cmd = c[0] >> 24;
    int quad = (cmd & 8) != 0, gour = (cmd & 0x10) != 0, tex = (cmd & 4) != 0, semi = (cmd & 2) != 0, raw = (cmd & 1) != 0;
    int n = quad ? 4 : 3, i = 0, k = 0;
    PV p[4];
    int tpage = 0, clut = 0;
    uint32_t col = c[0];
    for (int v = 0; v < n; v++) {
        if (v > 0 && gour) col = c[k++];
        else if (v == 0) k = 1;
        uint32_t pos = c[k++];
        p[v].x = sx(pos) + ofs_x; p[v].y = sy(pos) + ofs_y;
        p[v].r = (int)(col & 255); p[v].g = (int)((col >> 8) & 255); p[v].b = (int)((col >> 16) & 255);
        p[v].u = p[v].v = 0;
        if (tex) {
            uint32_t uv = c[k++];
            p[v].u = (int)(uv & 255); p[v].v = (int)((uv >> 8) & 255);
            if (v == 0) clut = (int)(uv >> 16);
            if (v == 1) tpage = (int)(uv >> 16);
        }
        (void)i;
    }
    if (tex && raw) for (int v = 0; v < n; v++) p[v].r = p[v].g = p[v].b = 128;
    if (tex) e1 = (e1 & ~0x9FFu) | (tpage & 0x9FF);   /* polygons also set the drawing mode's page */
    emit(p, n, tex, tex && raw, semi, tpage, clut);
}

static void draw_rect(const uint32_t *c, int w, int h) {
    uint32_t cmd = c[0] >> 24;
    int tex = (cmd & 4) != 0, semi = (cmd & 2) != 0, raw = (cmd & 1) != 0;
    int k = 1;
    uint32_t pos = c[k++];
    int x = sx(pos) + ofs_x, y = sy(pos) + ofs_y, u = 0, v = 0, clut = 0;
    if (tex) { uint32_t uv = c[k++]; u = (int)(uv & 255); v = (int)((uv >> 8) & 255); clut = (int)(uv >> 16); }
    if (w < 0) { uint32_t wh = c[k++]; w = (int)(wh & 0x3FF); h = (int)((wh >> 16) & 0x1FF); }
    if (w <= 0 || h <= 0) return;
    int r = (int)(c[0] & 255), g = (int)((c[0] >> 8) & 255), b = (int)((c[0] >> 16) & 255);
    if (tex && raw) r = g = b = 128;
    int fx = (e1 >> 12) & 1, fy = (e1 >> 13) & 1;
    int ua = fx ? u : u, ub = fx ? u - w : u + w, va = v, vb = fy ? v - h : v + h;
    PV p[4] = {
        { x, y, r, g, b, ua, va }, { x + w, y, r, g, b, ub, va },
        { x, y + h, r, g, b, ua, vb }, { x + w, y + h, r, g, b, ub, vb },
    };
    emit(p, 4, tex, tex && raw, semi, (int)(e1 & 0x1FF), clut);
}

static void draw_line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int semi) {
    /* a 1-pixel wide quad along the line */
    int dx = x1 - x0, dy = y1 - y0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    PV p[4];
    int ox = ax >= ay ? 0 : 1, oy = ax >= ay ? 1 : 0;
    int ex = ax >= ay ? (dx >= 0 ? 1 : -1) : 0, ey = ax >= ay ? 0 : (dy >= 0 ? 1 : -1);
    p[0] = (PV){ x0, y0, (int)(c0 & 255), (int)((c0 >> 8) & 255), (int)((c0 >> 16) & 255), 0, 0 };
    p[1] = (PV){ x1 + ex, y1 + ey, (int)(c1 & 255), (int)((c1 >> 8) & 255), (int)((c1 >> 16) & 255), 0, 0 };
    p[2] = p[0]; p[2].x += ox; p[2].y += oy;
    p[3] = p[1]; p[3].x += ox; p[3].y += oy;
    emit(p, 4, 0, 0, semi, 0, 0);
}

static void fill(const uint32_t *c) {
    int x = (int)(c[1] & 0x3F0), y = (int)((c[1] >> 16) & 0x1FF);
    int w = (int)(((c[2] & 0x3FF) + 15) & ~15), h = (int)((c[2] >> 16) & 0x1FF);
    if (w <= 0 || h <= 0) return;
    if (x + w > 1024) w = 1024 - x;
    if (y + h > 512) h = 512 - y;
    if (!in_frame) begin_frame();
    /* blocks partly covered and STALE must reach the chip first; the rest is overwritten */
    push_stale(x, y, x + w, y + h);
    State s;
    memset(&s, 0, sizeof s);
    s.tex = -1; s.blend = -1; s.sx0 = x; s.sy0 = y; s.sx1 = x + w; s.sy1 = y + h;
    use_state(&s, 6);
    int r = (int)(c[0] & 255), g = (int)((c[0] >> 8) & 255), b = (int)((c[0] >> 16) & 255);
    PV p[4] = { { x, y, r, g, b, 0, 0 }, { x + w, y, r, g, b, 0, 0 }, { x, y + h, r, g, b, 0, 0 }, { x + w, y + h, r, g, b, 0, 0 } };
    static const int tri4[6] = { 0, 1, 2, 1, 3, 2 };
    for (int k = 0; k < 6; k++) {
        Vtx *o = &vbuf[vcount++];
        const PV *q = &p[tri4[k]];
        o->x = (int16_t)q->x; o->y = (int16_t)q->y; o->r = (uint8_t)r; o->g = (uint8_t)g; o->b = (uint8_t)b; o->a = 255; o->u = o->v = 0;
    }
    mark_drawn(x, y, x + w, y + h);
}

/* ---------------------------------------------------------------- gpulib's renderer interface (for the chip) */
int hw_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cycles_sum, int *cycles_last, int *last_cmd) {
    uint32_t *p = list, *end = list + count;
    uint32_t cmd = 0;
    while (p < end) {
        cmd = p[0] >> 24;
        int len = cmd_lengths[cmd];
        if (cmd >= 0x48 && cmd < 0x60 && (cmd & 8)) {   /* polyline: until the 0x5xxx5xxx terminator */
            int gour = (cmd & 0x10) != 0, step = gour ? 2 : 1;
            uint32_t *q = p + (gour ? 2 : 2);
            uint32_t *t = p + 1 + (gour ? 0 : 0);
            (void)q;
            int found = 0;
            for (t = p + 3; t < end; t += step) if ((t[0] & 0xF000F000) == 0x50005000) { found = 1; break; }
            if (!found) { cmd = (uint32_t)-1; break; }
            uint32_t c0 = p[0], v0 = p[1];
            for (uint32_t *s = p + 2; s < t; s += step) {
                uint32_t c1 = gour ? s[0] : p[0], v1 = gour ? s[1] : s[0];
                draw_line(sx(v0) + ofs_x, sy(v0) + ofs_y, c0, sx(v1) + ofs_x, sy(v1) + ofs_y, c1, (cmd & 2) != 0);
                c0 = c1; v0 = v1;
            }
            p = t + 1;
            continue;
        }
        if (p + 1 + len > end) { cmd = (uint32_t)-1; break; }
        switch (cmd) {
        case 0x02: fill(p); break;
        case 0x20 ... 0x3F: draw_poly(p); break;
        case 0x40 ... 0x47: case 0x50 ... 0x57:   /* single lines */
            if (cmd & 0x10) draw_line(sx(p[1]) + ofs_x, sy(p[1]) + ofs_y, p[0], sx(p[3]) + ofs_x, sy(p[3]) + ofs_y, p[2], (cmd & 2) != 0);
            else draw_line(sx(p[1]) + ofs_x, sy(p[1]) + ofs_y, p[0], sx(p[2]) + ofs_x, sy(p[2]) + ofs_y, p[0], (cmd & 2) != 0);
            break;
        case 0x60 ... 0x67: draw_rect(p, -1, -1); break;
        case 0x68 ... 0x6F: draw_rect(p, 1, 1); break;
        case 0x70 ... 0x77: draw_rect(p, 8, 8); break;
        case 0x78 ... 0x7F: draw_rect(p, 16, 16); break;
        case 0x1F: case 0x80 ... 0xDF: goto out;   /* gpulib does these */
        case 0xE1 ... 0xE6: ex_regs[(p[0] >> 24) & 7] = p[0]; ex_reg(p[0]); break;
        default: break;
        }
        p += 1 + len;
    }
out:
    ex_regs[1] = (ex_regs[1] & ~0x1FFu) | (e1 & 0x1FF);
    *last_cmd = (int)cmd;
    (void)cycles_sum; (void)cycles_last;
    return (int)(p - list);
}
void hw_sync_ecmds(uint32_t *ecmds) { for (int i = 1; i <= 6; i++) ex_reg(ecmds[i]); }

/* ---------------------------------------------------------------- the picture on the top screen */
static u32 getenv_dbg_color = 0x000000FF;
/* a 24-bit display (the movies): the CPU converts gpu.vram into the movie texture, drawn like the normal picture */
static void present24(int x, int y, int w, int h) {
    int rows = h > 240 ? 240 : h, cols = w > 400 ? 400 : w;
    if (cols > 512) cols = 512;
    hw_sync_read(x, y, (w * 3 + 1) / 2, rows);   /* what the chip drew there (the black borders) */
    if (!in_frame) begin_frame();
    uint16_t *dst = (uint16_t *)movie.data;
    static uint16_t xoff[512];   /* tile_off splits into a part from x and a part from y */
    if (!xoff[1]) for (int i = 0; i < 512; i++) xoff[i] = (uint16_t)tile_off((uint32_t)i, 0, 512);
    for (int j = 0; j < rows; j++) {
        const uint8_t *row = (const uint8_t *)&gpu.vram[((y + j) & 511) * 1024];
        uint16_t *d = dst + tile_off(0, (uint32_t)(255 - j), 512);
        int o = (x * 2) & 2047;
        if (o + cols * 3 <= 2048) {
            const uint8_t *p = row + o;
            for (int i = 0; i < cols; i++, p += 3) d[xoff[i]] = (uint16_t)((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3);
        } else
            for (int i = 0; i < cols; i++) {
                int k = (o + i * 3) & 2047;
                uint8_t r = row[k], g = row[(k + 1) & 2047], b = row[(k + 2) & 2047];
                d[xoff[i]] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
            }
    }
    C3D_TexFlush(&movie);
    flush_batch();
    C3D_RenderTargetClear(rt_top, C3D_CLEAR_ALL, 0x000000FF, 0);
    C3D_FrameDrawOn(rt_top);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj_top);
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_TexBind(0, &movie);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / 512, 1.0f / 256, 0, 0);
    int x0 = (400 - cols) / 2, y0 = (240 - rows) / 2;
    Vtx q[4] = {
        { (int16_t)x0, (int16_t)y0, 255, 255, 255, 255, 0, 0 },
        { (int16_t)(x0 + cols), (int16_t)y0, 255, 255, 255, 255, (int16_t)cols, 0 },
        { (int16_t)x0, (int16_t)(y0 + rows), 255, 255, 255, 255, 0, (int16_t)rows },
        { (int16_t)(x0 + cols), (int16_t)(y0 + rows), 255, 255, 255, 255, (int16_t)cols, (int16_t)rows },
    };
    static const int tri4[6] = { 0, 1, 2, 1, 3, 2 };
    for (int k = 0; k < 6; k++) vbuf[vcount + k] = q[tri4[k]];
    C3D_DrawArrays(GPU_TRIANGLES, vcount, 6);
    vcount += 6;
    vfirst = vcount;
    batch.tex = -2;   /* the next drawing sets its texture again */
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / 256, 1.0f / 256, 0, 0);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj_vram);
    end_frame(0);
}
void hw_present(int x, int y, int w, int h, int enabled) {
    if ((enabled & 2) && movie_ok && w > 0 && h > 0) { present24(x, y, w, h); return; }
    enabled &= 1;
    if (!in_frame) begin_frame();
    if (enabled && w > 0 && h > 0) push_stale(x, y, x + w, y + h);
    flush_batch();
    C3D_RenderTargetClear(rt_top, C3D_CLEAR_ALL, getenv_dbg_color, 0);
    C3D_FrameDrawOn(rt_top);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj_top);
    if (enabled && w > 0 && h > 0) {
        int rows = h > 256 ? h / 2 : h;
        if (rows > 240) rows = 240;
        /* the picture fills the 400 wide screen (asked: stretched), with smooth texels so the columns don't come
         * out uneven; coordinates in half texels, half a texel inside */
        int outw = w > 400 ? 400 : w, x0, y0 = (240 - rows) / 2;
        int sm = w < 400;
        if (sm) outw = 400;
        x0 = (400 - outw) / 2;
        State s = { -4, 1, -1, 0, 0, 0, 400, 240 };   /* -4: the target as texture */
        C3D_TexEnv *env = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env);
        /* darker while the bottom menu is used with the buttons (ui/panel.c: port_top_dim 0..256) */
        extern int port_top_dim;
        uint8_t lum = (uint8_t)(255 - port_top_dim * 150 / 256);
        C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        C3D_TexSetFilter(&target, sm ? GPU_LINEAR : GPU_NEAREST, sm ? GPU_LINEAR : GPU_NEAREST);
        C3D_TexBind(0, &target);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, sm ? 1.0f / 2048 : 1.0f / 1024, sm ? 1.0f / 1024 : 1.0f / 512, 0, 0);
        if (vcount + 6 > MAXV) vcount = vfirst;   /* (cannot happen: drawing ended above) */
        int sh = rows == h ? h : h;
        int ua = sm ? 2 * x + 1 : x, ub = sm ? 2 * (x + w) - 1 : x + w, va = sm ? 2 * y + 1 : y, vb = sm ? 2 * (y + sh) - 1 : y + sh;
        Vtx q[4] = {
            { (int16_t)x0, (int16_t)y0, lum, lum, lum, 255, (int16_t)ua, (int16_t)va },
            { (int16_t)(x0 + outw), (int16_t)y0, lum, lum, lum, 255, (int16_t)ub, (int16_t)va },
            { (int16_t)x0, (int16_t)(y0 + rows), lum, lum, lum, 255, (int16_t)ua, (int16_t)vb },
            { (int16_t)(x0 + outw), (int16_t)(y0 + rows), lum, lum, lum, 255, (int16_t)ub, (int16_t)vb },
        };
        static const int tri4[6] = { 0, 1, 2, 1, 3, 2 };
        for (int k = 0; k < 6; k++) vbuf[vcount + k] = q[tri4[k]];
        C3D_DrawArrays(GPU_TRIANGLES, vcount, 6);
        vcount += 6;
        vfirst = vcount;
        (void)s;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / 256, 1.0f / 256, 0, 0);
        C3D_TexSetFilter(&target, GPU_NEAREST, GPU_NEAREST);
    }
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj_vram);
    end_frame(0);
}

/* ---------------------------------------------------------------- start */
int hw_init(void) {
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4)) return 0;
    if (!C3D_TexInitVRAM(&target, 1024, 512, GPU_RGBA5551) && !C3D_TexInit(&target, 1024, 512, GPU_RGBA5551)) return 0;
    memset(target.data, 0, 1024 * 512 * 2);
    rt_vram = C3D_RenderTargetCreateFromTex(&target, GPU_TEXFACE_2D, 0, -1);
    rt_top = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (!rt_vram || !rt_top) return 0;
    C3D_RenderTargetSetOutput(rt_top, GFX_TOP, GFX_LEFT,
        GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    C3D_TexSetFilter(&target, GPU_NEAREST, GPU_NEAREST);
    if (!C3D_TexInit(&stage, STG_W, STG_H, GPU_RGBA5551)) return 0;
    C3D_TexSetFilter(&stage, GPU_NEAREST, GPU_NEAREST);
    movie_ok = C3D_TexInit(&movie, 512, 256, GPU_RGB565);
    if (movie_ok) { C3D_TexSetFilter(&movie, GPU_LINEAR, GPU_LINEAR); memset(movie.data, 0, 512 * 256 * 2); }
    vbuf = linearAlloc(MAXV * sizeof(Vtx));
    if (!vbuf) return 0;
    for (ntex = 0; ntex < NTEX_MAX; ntex++) {
        if (linearSpaceFree() < 256 * 256 * 2 + LINEAR_RESERVE) break;
        if (!C3D_TexInit(&texc[ntex].tex, 256, 256, GPU_RGBA5551)) break;
        C3D_TexSetFilter(&texc[ntex].tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&texc[ntex].tex, GPU_REPEAT, GPU_REPEAT);
    }
    if (ntex < 16) return 0;
    dvlb = DVLB_ParseFile((u32 *)gpu_hw_shbin, gpu_hw_shbin_size);
    shaderProgramInit(&prog);
    shaderProgramSetVsh(&prog, &dvlb->DVLE[0]);
    C3D_BindProgram(&prog);
    u_proj = shaderInstanceGetUniformLocation(prog.vertexShader, "projection");
    u_tc = shaderInstanceGetUniformLocation(prog.vertexShader, "tcscale");
    C3D_AttrInfo *ai = C3D_GetAttrInfo();
    AttrInfo_Init(ai);
    AttrInfo_AddLoader(ai, 0, GPU_SHORT, 2);
    AttrInfo_AddLoader(ai, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(ai, 2, GPU_SHORT, 2);
    C3D_BufInfo *bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, vbuf, sizeof(Vtx), 3, 0x210);
    /* PS1 coordinates: x 0..1024 left to right, y 0..512 = rows 0..511 of the target */
    Mtx_Ortho(&proj_vram, 0.0f, 1024.0f, 0.0f, 512.0f, -1.0f, 1.0f, true);
    Mtx_OrthoTilt(&proj_top, 0.0f, 400.0f, 240.0f, 0.0f, -1.0f, 1.0f, true);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_proj, &proj_vram);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_tc, 1.0f / 256, 1.0f / 256, 0, 0);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_CullFace(GPU_CULL_NONE);
    memset(blk, STALE, sizeof blk);   /* the chip has nothing yet */
    return 1;
}

/* ---------------------------------------------------------------- gpulib's renderer: the chip or Unai */
int port_hw;   /* 1: drawing with the chip */
int unai_renderer_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cs, int *cl, int *lc);
int unai_renderer_init(void);
void unai_renderer_finish(void);
void unai_renderer_sync_ecmds(uint32_t *ecmds);
void unai_renderer_update_caches(int x, int y, int w, int h, int state_changed);
void unai_renderer_flush_queues(void);
void unai_renderer_set_interlace(int enable, int is_odd);
void unai_renderer_set_config(const struct rearmed_cbs *config);
void unai_renderer_notify_screen_change(const struct psx_gpu_screen *screen);

int renderer_do_cmd_list(uint32_t *list, int count, uint32_t *ex_regs, int *cs, int *cl, int *lc) {
    return port_hw ? hw_do_cmd_list(list, count, ex_regs, cs, cl, lc) : unai_renderer_do_cmd_list(list, count, ex_regs, cs, cl, lc);
}
int renderer_init(void) { return unai_renderer_init(); }
void renderer_finish(void) { unai_renderer_finish(); }
void renderer_sync_ecmds(uint32_t *ecmds) { if (port_hw) hw_sync_ecmds(ecmds); else unai_renderer_sync_ecmds(ecmds); }
void renderer_update_caches(int x, int y, int w, int h, int state_changed) {
    if (port_hw) hw_cpu_wrote(x, y, w, h);
    else unai_renderer_update_caches(x, y, w, h, state_changed);
}
void renderer_flush_queues(void) { unai_renderer_flush_queues(); }
void renderer_set_interlace(int enable, int is_odd) { unai_renderer_set_interlace(enable, is_odd); }
void renderer_set_config(const struct rearmed_cbs *config) { unai_renderer_set_config(config); }
void renderer_notify_screen_change(const struct psx_gpu_screen *screen) { unai_renderer_notify_screen_change(screen); }

/* gpulib's hooks for transfers (pr/plugins/gpulib/gpu.c) */
void port_vram_before_read(int x, int y, int w, int h) { if (port_hw) hw_sync_read(x, y, w, h); }
void port_vram_before_write(int x, int y, int w, int h) { if (port_hw) hw_before_write(x, y, w, h); }
