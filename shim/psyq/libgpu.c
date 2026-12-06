/* libgpu: la GPU de la PS1. Las funciones arman los mismos comandos GP0/GP1 que la biblioteca original y se los
 * pasan a gpulib (pr/plugins/gpulib), que mantiene la VRAM y los dibuja con su dibujante (Unai, o el chip de la
 * 3DS más adelante).
 *
 * Las listas de dibujo (OT): cada primitiva empieza con una etiqueta de 32 bits: 8 bits de largo (en palabras) y
 * 24 bits de dirección de la siguiente. DrawOTag recorre esa cadena. Las direcciones de 24 bits son las del port
 * tal cual (todo vive debajo de los 16 MB, ver inc/psyq/libgpu.h nextPrim). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"
#include <libgpu.h>

/* the GPU (shim/gpu/glue.c, or rt/gpu_thread.c on the 3DS: there the commands go to a queue that the other core
 * draws, and port_gpu_sync waits for it) */
void port_gp0_mem(const uint32_t *w, int n);
void port_gp1(uint32_t w);
void port_gpu_read(uint32_t *w, int n);
void port_gpu_sync(void);

static DISPENV cur_disp;
static int disp_enabled;

static void gp0(uint32_t w) { port_gp0_mem(&w, 1); }

/* ---- primitivas: el código del comando y el largo ---- */
#define SETP(name, type, len, code) void name(type *p) { setlen(p, len); setcode(p, code); }
SETP(SetPolyF3, POLY_F3, 4, 0x20)
SETP(SetPolyFT3, POLY_FT3, 7, 0x24)
SETP(SetPolyG3, POLY_G3, 6, 0x30)
SETP(SetPolyGT3, POLY_GT3, 9, 0x34)
SETP(SetPolyF4, POLY_F4, 5, 0x28)
SETP(SetPolyFT4, POLY_FT4, 9, 0x2C)
SETP(SetPolyG4, POLY_G4, 8, 0x38)
SETP(SetPolyGT4, POLY_GT4, 12, 0x3C)
SETP(SetSprt8, SPRT_8, 3, 0x74)
SETP(SetSprt16, SPRT_16, 3, 0x7C)
SETP(SetSprt, SPRT, 4, 0x64)
SETP(SetTile1, TILE_1, 2, 0x68)
SETP(SetTile8, TILE_8, 2, 0x70)
SETP(SetTile16, TILE_16, 2, 0x78)
SETP(SetTile, TILE, 3, 0x60)
SETP(SetLineF2, LINE_F2, 3, 0x40)
SETP(SetLineG2, LINE_G2, 4, 0x50)
/* the polylines end with the terminator word (0x55555555), like PsyQ's; without it the GPU keeps reading the next
 * words as more points (the menus' yellow selector is a LINE_F3) */
void SetLineF3(LINE_F3 *p) { setLineF3(p); }
void SetLineG3(LINE_G3 *p) { setLineG3(p); }
void SetLineF4(LINE_F4 *p) { setLineF4(p); }
void SetLineG4(LINE_G4 *p) { setLineG4(p); }

void SetSemiTrans(void *p, int abe) {
    if (abe) setSemiTrans(p, 1); else setSemiTrans(p, 0);
}
void SetShadeTex(void *p, int tge) {
    if (tge) setShadeTex(p, 1); else setShadeTex(p, 0);
}
void AddPrim(void *ot, void *p) { addPrim(ot, p); }
void AddPrims(void *ot, void *p0, void *p1) { addPrims(ot, p0, p1); }
void CatPrim(void *p0, void *p1) { catPrim(p0, p1); }
void TermPrim(void *p) { termPrim(p); }

u_short GetTPage(int tp, int abr, int x, int y) { return (u_short)getTPage(tp, abr, x, y); }
u_short GetClut(int x, int y) { return (u_short)getClut(x, y); }

/* ---- drawing environment packets ---- */
static uint32_t e1_tpage(u_short tpage, int dtd, int dfe) {
    return 0xE1000000u | (tpage & 0x7FF) | (dtd ? 0x200 : 0) | (dfe ? 0x400 : 0);
}
static uint32_t e2_twin(const RECT *tw) {
    /* the texture window in 8-pixel units: mask = ~(w - 1) / 8, offset = x / 8 */
    uint32_t mx = tw->w ? ((~(tw->w - 1)) & 0xFF) >> 3 : 0, my = tw->h ? ((~(tw->h - 1)) & 0xFF) >> 3 : 0;
    uint32_t ox = (tw->x >> 3) & 0x1F, oy = (tw->y >> 3) & 0x1F;
    return 0xE2000000u | mx | my << 5 | ox << 10 | oy << 15;
}

void SetDrawArea(DR_AREA *p, RECT *r) {
    setlen(p, 2);
    p->code[0] = 0xE3000000u | (r->x & 0x3FF) | (r->y & 0x3FF) << 10;
    int x1 = r->x + r->w - 1, y1 = r->y + r->h - 1;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    p->code[1] = 0xE4000000u | (x1 & 0x3FF) | (y1 & 0x3FF) << 10;
}
void SetDrawOffset(DR_OFFSET *p, u_short *ofs) {
    setlen(p, 2);
    p->code[0] = 0xE5000000u | (ofs[0] & 0x7FF) | (ofs[1] & 0x7FF) << 11;
    p->code[1] = 0;
}
void SetDrawMode(DR_MODE *p, int dfe, int dtd, int tpage, RECT *tw) {
    setlen(p, 2);
    p->code[0] = e1_tpage((u_short)tpage, dtd, dfe);
    p->code[1] = tw ? e2_twin(tw) : 0xE2000000u;
}
void SetDrawTPage(DR_TPAGE *p, int dfe, int dtd, int tpage) {
    setlen(p, 1);
    p->code[0] = e1_tpage((u_short)tpage, dtd, dfe);
}
void SetTexWindow(DR_TWIN *p, RECT *tw) {
    setlen(p, 2);
    p->code[0] = e2_twin(tw);
    p->code[1] = 0;
}
void SetDrawStp(DR_STP *p, int pbw) {
    setlen(p, 2);
    p->code[0] = 0xE6000000u | (pbw ? 1 : 0);
    p->code[1] = 0;
}
/* a LoadImage inside a list: GP0 0xA0, the rectangle, the pixels follow in the packet */
void SetDrawLoad(DR_LOAD *p, RECT *r) {
    setlen(p, (r->w * r->h + 1) / 2 + 4 > 0xFF ? 0xFF : (r->w * r->h + 1) / 2 + 4);
    p->code[0] = 0xA0000000u;
    p->code[1] = (uint32_t)(r->x & 0xFFFF) | (uint32_t)r->y << 16;
    p->code[2] = (uint32_t)(r->w & 0xFFFF) | (uint32_t)r->h << 16;
}

void SetDrawEnv(DR_ENV *dr, DRAWENV *env) {
    uint32_t *c = (uint32_t *)dr->code;
    int n = 0;
    c[n++] = 0xE3000000u | (env->clip.x & 0x3FF) | (env->clip.y & 0x3FF) << 10;
    {
        int x1 = env->clip.x + env->clip.w - 1, y1 = env->clip.y + env->clip.h - 1;
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        c[n++] = 0xE4000000u | (x1 & 0x3FF) | (y1 & 0x3FF) << 10;
    }
    c[n++] = 0xE5000000u | (uint32_t)((env->clip.x + env->ofs[0]) & 0x7FF) | (uint32_t)((env->clip.y + env->ofs[1]) & 0x7FF) << 11;
    c[n++] = e1_tpage(env->tpage, env->dtd, env->dfe);
    c[n++] = e2_twin(&env->tw);
    c[n++] = 0xE6000000u;
    if (env->isbg) {   /* clear the clip area with the background colour */
        c[n++] = 0x02000000u | env->r0 | env->g0 << 8 | (uint32_t)env->b0 << 16;
        c[n++] = (uint32_t)(env->clip.x & 0x3FF) | (uint32_t)(env->clip.y & 0x1FF) << 16;
        c[n++] = (uint32_t)(env->clip.w & 0x7FF) | (uint32_t)(env->clip.h & 0x1FF) << 16;
    }
    setlen(dr, n);
}

DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof *env);
    setRECT(&env->clip, x, y, w, h);
    env->tpage = 10;
    env->dtd = 1;
    return env;
}
DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h) {
    memset(env, 0, sizeof *env);
    setRECT(&env->disp, x, y, w, h);
    return env;
}

DRAWENV *PutDrawEnv(DRAWENV *env) {
    DR_ENV dr;
    SetDrawEnv(&dr, env);
    port_gp0_mem((uint32_t *)dr.code, (int)getlen(&dr));
    return env;
}

static int disp_width_code(int w) {
    if (w > 560) return 3;   /* 640 */
    if (w > 400) return 7;   /* 512 (hres bit) */
    if (w > 352) return 2;   /* 368 */
    if (w > 280) return 1;   /* 320 */
    return 0;                /* 256 */
}
static uint32_t disp_seq;
uint32_t port_gpu_disp_seq(void) { return disp_seq; }   /* cambia con cada PutDispEnv: hay imagen nueva */
DISPENV *PutDispEnv(DISPENV *env) {
    cur_disp = *env;
    disp_seq++;
    port_gp1(0x05000000u | (env->disp.x & 0x3FF) | (uint32_t)(env->disp.y & 0x1FF) << 10);
    int hc = disp_width_code(env->disp.w);
    uint32_t mode = (uint32_t)(hc & 3) | (hc & 4 ? 0x40 : 0) | (env->disp.h > 256 ? 0x24 : 0) |
                    (env->isrgb24 ? 0x10 : 0) | (env->isinter ? 0x20 : 0);
    port_gp1(0x08000000u | mode);
    /* the visible range: 2560 GPU clocks wide from 0x260, the lines from 16 */
    port_gp1(0x06000000u | 0x260 | (0x260 + 2560) << 12);
    int h = env->disp.h > 256 ? env->disp.h / 2 : env->disp.h;
    port_gp1(0x07000000u | 16 | (uint32_t)(16 + h) << 10);
    return env;
}
DISPENV *GetDispEnv(DISPENV *env) { *env = cur_disp; return env; }
void SetDispMask(int mask) { disp_enabled = mask != 0; port_gp1(0x03000000u | (mask ? 0 : 1)); }

void port_gpu_display(int *x, int *y, int *w, int *h, int *rgb24, int *enabled) {
    *x = cur_disp.disp.x; *y = cur_disp.disp.y; *w = cur_disp.disp.w; *h = cur_disp.disp.h;
    *rgb24 = cur_disp.isrgb24; *enabled = disp_enabled;
}

/* ---- images ---- */
static void image_cmd(uint32_t cmd, const RECT *r) {
    gp0(cmd);
    gp0((uint32_t)(r->x & 0xFFFF) | (uint32_t)(r->y & 0xFFFF) << 16);
    gp0((uint32_t)(r->w & 0xFFFF) | (uint32_t)(r->h & 0xFFFF) << 16);
}
int LoadImage(RECT *r, u_long *p) {
    if (r->w <= 0 || r->h <= 0) return 0;
    gp0(0x01000000u);   /* clear the texture cache */
    image_cmd(0xA0000000u, r);
    port_gp0_mem((uint32_t *)p, (r->w * r->h + 1) / 2);
    return 0;
}
int StoreImage(RECT *r, u_long *p) {
    if (r->w <= 0 || r->h <= 0) return 0;
    image_cmd(0xC0000000u, r);
    port_gpu_read((uint32_t *)p, (r->w * r->h + 1) / 2);
    return 0;
}
int MoveImage(RECT *r, int x, int y) {
    if (r->w <= 0 || r->h <= 0) return 0;
    gp0(0x80000000u);
    gp0((uint32_t)(r->x & 0xFFFF) | (uint32_t)(r->y & 0xFFFF) << 16);
    gp0((uint32_t)(x & 0xFFFF) | (uint32_t)(y & 0xFFFF) << 16);
    gp0((uint32_t)(r->w & 0xFFFF) | (uint32_t)(r->h & 0xFFFF) << 16);
    return 0;
}
/* ClearImage clears exactly its rectangle. The GPU's fill command works in steps of 16 pixels: the text code clears
 * one 12-pixel space at a time (drawString2) and with the Spanish patch's 8-pixel letters a fill would also erase
 * the letters next to it. Aligned rectangles use the fill; the rest is written as an image, row by row. */
int ClearImage(RECT *r, u_char cr, u_char cg, u_char cb) {
    if (r->w <= 0 || r->h <= 0) return 0;
    if ((r->x & 15) == 0 && (r->w & 15) == 0) {
        gp0(0x02000000u | cr | cg << 8 | (uint32_t)cb << 16);
        gp0((uint32_t)(r->x & 0x3FF) | (uint32_t)(r->y & 0x1FF) << 16);
        gp0((uint32_t)(r->w & 0x7FF) | (uint32_t)(r->h & 0x1FF) << 16);
        return 0;
    }
    static uint16_t row[1024 + 2];
    uint16_t c = (uint16_t)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10);
    int w = r->w > 1024 ? 1024 : r->w;
    for (int i = 0; i < w; i++) row[i] = c;
    for (int j = 0; j < r->h; j++) {
        RECT one = { r->x, (short)(r->y + j), (short)w, 1 };
        LoadImage(&one, (u_long *)row);
    }
    return 0;
}
int ClearImage2(RECT *r, u_char cr, u_char cg, u_char cb) { return ClearImage(r, cr, cg, cb); }
u_short LoadClut(u_long *clut, int x, int y) {
    RECT r = { (short)x, (short)y, 256, 1 };
    LoadImage(&r, clut);
    return (u_short)getClut(x, y);
}
u_short LoadClut2(u_long *clut, int x, int y) {
    RECT r = { (short)x, (short)y, 16, 1 };
    LoadImage(&r, clut);
    return (u_short)getClut(x, y);
}
u_short LoadTPage(u_long *pix, int tp, int abr, int x, int y, int w, int h) {
    RECT r = { (short)x, (short)y, (short)(tp == 0 ? w / 4 : tp == 1 ? w / 2 : w), (short)h };
    LoadImage(&r, pix);
    return (u_short)getTPage(tp, abr, x, y);
}

/* ---- the list walk ---- */
void DrawOTag(u_long *p) {
    uint32_t *t = (uint32_t *)p;
    int guard = 0;
    while (t && guard++ < 0x100000) {
        uint32_t tag = *t, len = tag >> 24;
        if (len) port_gp0_mem(t + 1, (int)len);
        uint32_t next = tag & 0xFFFFFF;
        if (next == 0xFFFFFF) break;
        t = (uint32_t *)(uintptr_t)next;
    }
}
void DrawOTagEnv(u_long *p, DRAWENV *env) { PutDrawEnv(env); DrawOTag(p); }
void DrawPrim(void *p) { port_gp0_mem((uint32_t *)p + 1, (int)getlen(p)); }
u_long *ClearOTag(u_long *ot, int n) {
    for (int i = 0; i < n - 1; i++) setaddr(&ot[i], &ot[i + 1]), setlen(&ot[i], 0);
    termPrim(&ot[n - 1]);
    setlen(&ot[n - 1], 0);
    return ot;
}
u_long *ClearOTagR(u_long *ot, int n) {
    for (int i = n - 1; i > 0; i--) setaddr(&ot[i], &ot[i - 1]), setlen(&ot[i], 0);
    termPrim(&ot[0]);
    setlen(&ot[0], 0);
    return ot;
}

int DrawSync(int mode) { if (mode == 0) port_gpu_sync(); return 0; }
u_long DrawSyncCallback(void (*func)()) { (void)func; return 0; }
int ResetGraph(int mode) {
    static int inited;
    if (!inited) { port_gpu_init(); inited = 1; }
    if (mode == 0) port_gp1(0x00000000u);    /* full reset */
    else if (mode == 1) port_gp1(0x01000000u);
    return 0;
}
int SetGraphDebug(int level) { (void)level; return 0; }
int SetGraphQueue(int mode) { (void)mode; return 0; }
int GetGraphType(void) { return 0; }
int GetGraphDebug(void) { return 0; }
void SetDispMaskDummy(void) {}

/* ---- TIM images: OpenTIM fija dónde empiezan, ReadTIM lee una y avanza a la siguiente ---- */
static uint32_t *tim_next;
static RECT tim_crect, tim_prect;
int OpenTIM(u_long *addr) { tim_next = (uint32_t *)addr; return 0; }
TIM_IMAGE *ReadTIM(TIM_IMAGE *t) {
    uint32_t *p = tim_next;
    if (!p || (p[0] & 0xFF) != 0x10) return NULL;
    t->mode = p[1];
    p += 2;
    t->crect = NULL; t->caddr = NULL;
    if (t->mode & 8) {
        uint32_t len = p[0];
        tim_crect.x = (short)(p[1] & 0xFFFF); tim_crect.y = (short)(p[1] >> 16);
        tim_crect.w = (short)(p[2] & 0xFFFF); tim_crect.h = (short)(p[2] >> 16);
        t->crect = &tim_crect; t->caddr = (u_long *)(p + 3);
        p += len / 4;
    }
    uint32_t len = p[0];
    tim_prect.x = (short)(p[1] & 0xFFFF); tim_prect.y = (short)(p[1] >> 16);
    tim_prect.w = (short)(p[2] & 0xFFFF); tim_prect.h = (short)(p[2] >> 16);
    t->prect = &tim_prect; t->paddr = (u_long *)(p + 3);
    tim_next = p + len / 4;
    return t;
}
