/* libgs: la biblioteca de gráficos "extendida" de la PS1 (doble buffer, listas por profundidad, sprites, modelos TMD
 * con luces), escrita de nuevo sobre libgpu y la GTE del port.
 *
 * Las listas de libgs (GsOT) son arreglos de etiquetas encadenadas de atrás hacia adelante: org[N-1] (lo más lejano)
 * se dibuja primero y org[0] (lo más cercano) al final. Los paquetes (primitivas de la GPU) se escriben en el área
 * de trabajo que el juego da con GsSetWorkBase y se cuelgan de la etiqueta de su profundidad.
 *
 * Modelos TMD: cada objeto tiene vértices, normales y primitivas (triángulos y cuadriláteros planos/degradados, con o
 * sin textura, con o sin luz). GsSortObject4J los transforma con la GTE (RotTransPers), descarta las caras de atrás,
 * calcula la luz (NormalColorCol) y arma los paquetes. Los formatos de cada primitiva son los TMD_P_* de libgs.h. */
#include <stdint.h>
#include <string.h>
#include "port.h"
#include "port_tmd.h"
#include <libgte.h>
#include <libgpu.h>
#include <libgs.h>

void port_gte_rtps_v(const SVECTOR *v, int32_t *sxy, uint16_t *sz, int32_t *ir0);
uint32_t port_gte_flag(void);
void port_gte_ncc(const SVECTOR *n, const CVECTOR *in, CVECTOR *out);

/* ---- globals of libgs the game uses ---- */
_GsPOSITION POSITION;
DRAWENV GsDRAWENV;
DISPENV GsDISPENV;
MATRIX GsLSMATRIX, GsWSMATRIX, GsWSMATRIX_ORG, GsLIGHTWSMATRIX;
MATRIX GsIDMATRIX = { { { 4096, 0, 0 }, { 0, 4096, 0 }, { 0, 0, 4096 } }, { 0, 0, 0 } };
MATRIX GsIDMATRIX2 = { { { 4096, 0, 0 }, { 0, 4096, 0 }, { 0, 0, 4096 } }, { 0, 0, 0 } };
PACKET *GsOUT_PACKET_P;
int GsLIGHT_MODE;
u_long GsMATE_C, GsLMODE, GsLIGNR, GsLIOFF, GsZOVER, GsBACKC, GsNDIV, GsTRATE, GsTON, GsDISPON;
_GsFCALL GsFCALL4, GsFCALL5;
short PSDIDX;
u_long PSDCNT;
short PSDBASEX[2], PSDBASEY[2];
static short PSDOFSX[2], PSDOFSY[2];
RECT CLIP2;
long HWD0, VWD0, GsADIVZ;
short GsADIVW, GsADIVH;
static u_short disp_w, disp_h, gs_ofs_mode;
static long near_clip = 1;
static MATRIX light_dirs, light_cols;

/* ---- display buffers ---- */
void GsInitGraph(unsigned short w, unsigned short h, unsigned short intmode, unsigned short dith, unsigned short vrammode) {
    (void)vrammode;
    ResetGraph(0);
    disp_w = w; disp_h = h;
    gs_ofs_mode = intmode & 4;
    memset(&GsDRAWENV, 0, sizeof GsDRAWENV);
    GsDRAWENV.dtd = (u_char)(dith != 0);
    GsDRAWENV.dfe = 0;
    PSDIDX = 0; PSDCNT = 1;
    POSITION.offx = POSITION.offy = 0;
}
void GsInitGraph2(u_short w, u_short h, u_short intmode, u_short dith, u_short vrammode) { GsInitGraph(w, h, intmode, dith, vrammode); }

static void put_draw_buffer(void) {
    setRECT(&GsDRAWENV.clip, PSDBASEX[PSDIDX], PSDBASEY[PSDIDX], disp_w, disp_h);
    GsDRAWENV.ofs[0] = (short)(POSITION.offx + PSDOFSX[PSDIDX]);
    GsDRAWENV.ofs[1] = (short)(POSITION.offy + PSDOFSY[PSDIDX]);
    GsDRAWENV.isbg = 0;
    GsDRAWENV.tpage = 0;
    PutDrawEnv(&GsDRAWENV);
}
void GsDefDispBuff(unsigned short x0, unsigned short y0, unsigned short x1, unsigned short y1) {
    PSDBASEX[0] = x0; PSDBASEY[0] = y0; PSDBASEX[1] = x1; PSDBASEY[1] = y1;
    PSDOFSX[0] = PSDOFSX[1] = PSDOFSY[0] = PSDOFSY[1] = 0;   /* GsOFSGPU: the draw offset is the buffer itself */
    PSDIDX = 0;
    SetDefDispEnv(&GsDISPENV, x0, y0, disp_w, disp_h);
    put_draw_buffer();
}
void GsDefDispBuff2(u_short x0, u_short y0, u_short x1, u_short y1) { GsDefDispBuff(x0, y0, x1, y1); }
void GsSwapDispBuff(void) {
    SetDefDispEnv(&GsDISPENV, PSDBASEX[PSDIDX], PSDBASEY[PSDIDX], disp_w, disp_h);
    PutDispEnv(&GsDISPENV);
    PSDIDX ^= 1;
    PSDCNT++;
    if (!PSDCNT) PSDCNT = 1;
    put_draw_buffer();
}
int GsGetActiveBuff(void) { return PSDIDX; }
void GsSetDrawBuffClip(void) { put_draw_buffer(); }
void GsSetDrawBuffOffset(void) { put_draw_buffer(); }
void GsSetOrign(long x, long y) { POSITION.offx = (short)x; POSITION.offy = (short)y; }
void GsSetOffset(long x, long y) { POSITION.offx = (short)x; POSITION.offy = (short)y; }
void GsSetClip(RECT *clip) { GsDRAWENV.clip = *clip; PutDrawEnv(&GsDRAWENV); }
void GsClearDispArea(unsigned char r, unsigned char g, unsigned char b) {
    RECT rc = { (short)PSDBASEX[PSDIDX ^ 1], (short)PSDBASEY[PSDIDX ^ 1], (short)disp_w, (short)disp_h };
    ClearImage(&rc, r, g, b);
}

/* ---- ordering tables ---- */
void GsSetWorkBase(PACKET *p) { GsOUT_PACKET_P = p; }
PACKET *GsGetWorkBase(void) { return GsOUT_PACKET_P; }

static inline void ot_add(GsOT *ot, int idx, void *prim) {
    int n = 1 << ot->length;
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    addPrim(&ot->org[idx], prim);
}
void GsClearOt(unsigned short offset, unsigned short point, GsOT *ot) {
    int n = 1 << ot->length;
    ot->offset = offset;
    ot->point = point;
    for (int i = n - 1; i > 0; i--) { setaddr(&ot->org[i], &ot->org[i - 1]); setlen(&ot->org[i], 0); }
    setaddr(&ot->org[0], 0xFFFFFF);
    setlen(&ot->org[0], 0);
    ot->tag = &ot->org[n - 1];
}
GsOT *GsSortOt(GsOT *src, GsOT *dst) {
    int n = 1 << dst->length, p = (int)src->point;
    if (p >= n) p = n - 1;
    /* the end of src's chain: org[0] is the last tag, but primitives sorted at index 0 hang after it (the VS arena
     * floor sorts everything there), so follow them to the terminator before linking dst's next entry */
    uint32_t *q = (uint32_t *)&src->org[0];
    for (int guard = 0; (q[0] & 0xFFFFFF) != 0xFFFFFF && guard < 0x10000; guard++) q = (uint32_t *)(uintptr_t)(q[0] & 0xFFFFFF);
    setaddr(q, getaddr(&dst->org[p]));
    setaddr(&dst->org[p], src->tag);
    return dst;
}
GsOT *GsCutOt(GsOT *src, GsOT *dst) { (void)src; return dst; }
void GsDrawOt(GsOT *ot) { DrawOTag((u_long *)ot->tag); }
void GsDrawOtIO(GsOT *ot) { GsDrawOt(ot); }

void GsSortClear(unsigned char r, unsigned char g, unsigned char b, GsOT *ot) {
    uint32_t *p = (uint32_t *)GsOUT_PACKET_P;
    p[1] = 0x02000000u | r | g << 8 | (uint32_t)b << 16;
    p[2] = (uint32_t)(GsDRAWENV.clip.x & 0x3FF) | (uint32_t)(GsDRAWENV.clip.y & 0x1FF) << 16;
    p[3] = (uint32_t)(GsDRAWENV.clip.w & 0x7FF) | (uint32_t)(GsDRAWENV.clip.h & 0x1FF) << 16;
    setlen(p, 3);
    addPrim(ot->tag, p);
    GsOUT_PACKET_P = (PACKET *)(p + 4);
}
/* the game passes a primitive of its own (often on its stack): it is copied to the work area */
void GsSortPoly(void *pp, GsOT *ot, unsigned short pri) {
    uint32_t *d = (uint32_t *)GsOUT_PACKET_P, n = 1 + getlen(pp);
    memcpy(d, pp, n * 4);
    ot_add(ot, pri, d);
    GsOUT_PACKET_P = (PACKET *)(d + n);
}

/* the tpage for a sprite/box attribute: colour mode (bits 24-25), semi-transparency rate (28-29) */
static u_short attr_tpage(u_long attr, u_short tpage) {
    return (u_short)((tpage & ~0x1E0u) | ((attr >> 24) & 3) << 7 | ((attr >> 28) & 3) << 5);
}

void GsSortBoxFill(GsBOXF *bp, GsOT *ot, unsigned short pri) {
    if (bp->attribute & GsDOFF) return;
    TILE *t = (TILE *)GsOUT_PACKET_P;
    setTile(t);
    setXY0(t, bp->x, bp->y);
    setWH(t, bp->w, bp->h);
    setRGB0(t, bp->r, bp->g, bp->b);
    uint8_t *next = (uint8_t *)(t + 1);
    int semi = (bp->attribute & GsALON) != 0;
    if (semi) setSemiTrans(t, 1);
    ot_add(ot, pri, t);
    if (semi) {
        DR_TPAGE *d = (DR_TPAGE *)next;
        SetDrawTPage(d, 1, 0, attr_tpage(bp->attribute, 0));
        ot_add(ot, pri, d);
        next = (uint8_t *)(d + 1);
    }
    GsOUT_PACKET_P = (PACKET *)next;
}

static void sprite(GsSPRITE *sp, GsOT *ot, unsigned short pri, int fast, int flip) {
    if (sp->attribute & GsDOFF) return;
    int cm = (sp->attribute >> 24) & 3;
    int raw = (sp->attribute & GsLOFF) != 0, semi = (sp->attribute & GsALON) != 0;
    u_short tpage = attr_tpage(sp->attribute, sp->tpage);
    u_short clut = (u_short)getClut(sp->cx, sp->cy);
    uint8_t *next;
    if (fast && !flip) {
        SPRT *s = (SPRT *)GsOUT_PACKET_P;
        setSprt(s);
        setXY0(s, sp->x, sp->y);
        setWH(s, sp->w, sp->h);
        setUV0(s, sp->u, sp->v);
        s->clut = clut;
        setRGB0(s, sp->r, sp->g, sp->b);
        if (raw) setShadeTex(s, 1);
        if (semi) setSemiTrans(s, 1);
        ot_add(ot, pri, s);
        next = (uint8_t *)(s + 1);
    } else {
        POLY_FT4 *p = (POLY_FT4 *)GsOUT_PACKET_P;
        setPolyFT4(p);
        int w = sp->w, h = sp->h;
        int sx = fast ? 4096 : sp->scalex, sy = fast ? 4096 : sp->scaley;
        int ang = fast ? 0 : (int)(sp->rotate / 360);   /* 4096 per degree -> 4096 per turn */
        int s = rsin(ang), c = rcos(ang);
        /* GsSortSprite: the sprite's point (mx, my), its rotation and scaling center, goes at (x, y) (Net Yaroze
         * library reference); only GsSortFastSprite puts the top left corner there */
        int cx = fast ? sp->x + sp->mx : sp->x, cy = fast ? sp->y + sp->my : sp->y;
        const int lx[4] = { -sp->mx, w - sp->mx, -sp->mx, w - sp->mx }, ly[4] = { -sp->my, -sp->my, h - sp->my, h - sp->my };
        short xs[4], ys[4];
        for (int i = 0; i < 4; i++) {
            int x = lx[i] * sx >> 12, y = ly[i] * sy >> 12;
            xs[i] = (short)(cx + ((x * c - y * s) >> 12));
            ys[i] = (short)(cy + ((x * s + y * c) >> 12));
        }
        setXY4(p, xs[0], ys[0], xs[1], ys[1], xs[2], ys[2], xs[3], ys[3]);
        int u0 = sp->u, v0 = sp->v, u1 = sp->u + w - 1, v1 = sp->v + h - 1;
        if (u1 > 255) u1 = 255;
        if (v1 > 255) v1 = 255;
        if (flip & GsHFLIP) { int t = u0; u0 = u1; u1 = t; }
        if (flip & GsVFLIP) { int t = v0; v0 = v1; v1 = t; }
        setUV4(p, u0, v0, u1, v0, u0, v1, u1, v1);
        p->clut = clut;
        p->tpage = tpage;
        setRGB0(p, sp->r, sp->g, sp->b);
        if (raw) setShadeTex(p, 1);
        if (semi) setSemiTrans(p, 1);
        ot_add(ot, pri, p);
        next = (uint8_t *)(p + 1);
        (void)cm;
        GsOUT_PACKET_P = (PACKET *)next;
        return;
    }
    DR_TPAGE *d = (DR_TPAGE *)next;
    SetDrawTPage(d, 1, 0, tpage);
    ot_add(ot, pri, d);
    GsOUT_PACKET_P = (PACKET *)(d + 1);
}
void GsSortSprite(GsSPRITE *sp, GsOT *ot, unsigned short pri) { sprite(sp, ot, pri, 0, 0); }
void GsSortFastSprite(GsSPRITE *sp, GsOT *ot, unsigned short pri) { sprite(sp, ot, pri, 1, 0); }
void GsSortSpriteB(GsSPRITE *sp, GsOT *ot, unsigned short pri, unsigned short flip) { sprite(sp, ot, pri, 0, flip); }
void GsSortFastSpriteB(GsSPRITE *sp, GsOT *ot, unsigned short pri, unsigned short flip) { sprite(sp, ot, pri, 1, flip); }
void GsSortFlipSprite(GsSPRITE *sp, GsOT *ot, unsigned short pri) { sprite(sp, ot, pri, 0, GsHFLIP); }

void GsGetTimInfo(unsigned long *im, GsIMAGE *tim) {
    uint32_t *p = (uint32_t *)im;
    tim->pmode = p[0];
    p++;
    if (tim->pmode & 8) {
        uint32_t len = p[0];
        tim->cx = (short)(p[1] & 0xFFFF); tim->cy = (short)(p[1] >> 16);
        tim->cw = (u_short)(p[2] & 0xFFFF); tim->ch = (u_short)(p[2] >> 16);
        tim->clut = (unsigned long *)(p + 3);
        p += len / 4;
    }
    tim->px = (short)(p[1] & 0xFFFF); tim->py = (short)(p[1] >> 16);
    tim->pw = (u_short)(p[2] & 0xFFFF); tim->ph = (u_short)(p[2] >> 16);
    tim->pixel = (unsigned long *)(p + 3);
}

/* ---- coordinates and views ---- */
void GsInitCoordinate2(GsCOORDINATE2 *super, GsCOORDINATE2 *base) {
    base->flg = 0;
    base->coord = GsIDMATRIX;
    base->super = super;
    base->sub = NULL;
    if (super) super->sub = base;
}
void GsMulCoord0(MATRIX *m1, MATRIX *m2, MATRIX *m3) { CompMatrix(m1, m2, m3); }
void GsMulCoord2(MATRIX *m1, MATRIX *m2) { CompMatrix(m1, m2, m2); }
void GsMulCoord3(MATRIX *m1, MATRIX *m2) { CompMatrix(m1, m2, m1); }

static void local_world(GsCOORDINATE2 *c, MATRIX *out) {
    if (!c) { *out = GsIDMATRIX; return; }
    if (c->super) {
        MATRIX up;
        local_world(c->super, &up);
        CompMatrix(&up, &c->coord, out);
    } else *out = c->coord;
    c->workm = *out;
}
void GsGetLw(GsCOORDINATE2 *m, MATRIX *out) { local_world(m, out); }
void GsGetLs(GsCOORDINATE2 *m, MATRIX *out) { MATRIX lw; local_world(m, &lw); CompMatrix(&GsWSMATRIX, &lw, out); }
void GsGetLws(GsCOORDINATE2 *m, MATRIX *outw, MATRIX *outs) {
    local_world(m, outw);
    CompMatrix(&GsWSMATRIX, outw, outs);
}
void GsSetLsMatrix(MATRIX *mp) { GsLSMATRIX = *mp; SetRotMatrix(mp); SetTransMatrix(mp); }

/* inverse of a rotation+translation (the rotation's transpose) */
static void invert(const MATRIX *in, MATRIX *out) {
    MATRIX t;
    TransposeMatrix((MATRIX *)in, &t);
    VECTOR v = { -in->t[0], -in->t[1], -in->t[2], 0 }, r;
    ApplyMatrixLV(&t, &v, &r);
    t.t[0] = r.vx; t.t[1] = r.vy; t.t[2] = r.vz;
    *out = t;
}
static void apply_super(GsCOORDINATE2 *super) {
    if (!super) return;
    MATRIX lw, inv;
    local_world(super, &lw);
    invert(&lw, &inv);
    CompMatrix(&GsWSMATRIX, &inv, &GsWSMATRIX);
}
int GsSetRefView2(GsRVIEW2 *pv) {
    long dx = pv->vrx - pv->vpx, dy = pv->vry - pv->vpy, dz = pv->vrz - pv->vpz;
    if (!dx && !dy && !dz) return 1;
    while (dx > 0x7FFF || dx < -0x7FFF || dy > 0x7FFF || dy < -0x7FFF || dz > 0x7FFF || dz < -0x7FFF) { dx >>= 1; dy >>= 1; dz >>= 1; }
    long r = SquareRoot0(dx * dx + dz * dz);
    SVECTOR ang = { 0, 0, 0, 0 };
    MATRIX ry, rx, rz;
    ang.vy = (short)-ratan2(dx, dz);
    RotMatrixY(ang.vy, (ry = GsIDMATRIX, &ry));
    rx = GsIDMATRIX; RotMatrixX(ratan2(dy, r), &rx);
    rz = GsIDMATRIX; RotMatrixZ(pv->rz / 360, &rz);
    MulMatrix0(&rx, &ry, &GsWSMATRIX);
    MulMatrix0(&rz, &GsWSMATRIX, &GsWSMATRIX);
    VECTOR vp = { -pv->vpx, -pv->vpy, -pv->vpz, 0 }, t;
    ApplyMatrixLV(&GsWSMATRIX, &vp, &t);
    GsWSMATRIX.t[0] = t.vx; GsWSMATRIX.t[1] = t.vy; GsWSMATRIX.t[2] = t.vz;
    apply_super(pv->super);
    GsWSMATRIX_ORG = GsWSMATRIX;
    MulMatrix0(&light_dirs, &GsWSMATRIX, &GsLIGHTWSMATRIX);
    return 0;
}
int GsSetRefView2L(GsRVIEW2 *pv) { return GsSetRefView2(pv); }
int GsSetView2(GsVIEW2 *pv) {
    GsWSMATRIX = pv->view;
    apply_super(pv->super);
    GsWSMATRIX_ORG = GsWSMATRIX;
    return 0;
}
void GsSetProjection(long h) { SetGeomScreen(h); }
void GsSetNearClip(long n) { near_clip = n; }

/* ---- lights ---- */
static void update_light_ws(void) {
    /* the world light directions are kept in light_dirs; the GTE gets them rotated into object space when an
     * object's matrix is set (GsSetLightMatrix) */
    GsLIGHTWSMATRIX = light_dirs;
    SetColorMatrix(&light_cols);
}
int GsSetFlatLight(int id, GsF_LIGHT *lt) {
    if (id < 0 || id > 2) return -1;
    long x = lt->vx, y = lt->vy, z = lt->vz;
    long len = SquareRoot0(x * x + y * y + z * z);
    if (!len) len = 1;
    light_dirs.m[id][0] = (short)(-x * 4096 / len);
    light_dirs.m[id][1] = (short)(-y * 4096 / len);
    light_dirs.m[id][2] = (short)(-z * 4096 / len);
    light_cols.m[0][id] = (short)(lt->r << 4);
    light_cols.m[1][id] = (short)(lt->g << 4);
    light_cols.m[2][id] = (short)(lt->b << 4);
    update_light_ws();
    return 0;
}
void GsSetAmbient(long r, long g, long b) { SetBackColor(r >> 4, g >> 4, b >> 4); }
void GsSetLightMode(int mode) { GsLIGHT_MODE = mode; }
void GsSetFogParam(GsFOGPARAM *f) { (void)f; }
/* the object's light matrix: the world lights in the object's frame (light dirs * local-world rotation) */
void GsSetLightMatrix(MATRIX *mp) {
    MATRIX m;
    MulMatrix0(&GsLIGHTWSMATRIX, mp, &m);
    SetLightMatrix(&m);
}
void GsSetLightMatrix2(MATRIX *mp) { SetLightMatrix(mp); }

void GsInit3D(void) {
    InitGeom();
    SetGeomOffset(0, 0);
    SetGeomScreen(1000);
    memset(&light_dirs, 0, sizeof light_dirs);
    memset(&light_cols, 0, sizeof light_cols);
    GsWSMATRIX = GsIDMATRIX;
    GsLIGHTWSMATRIX = GsIDMATRIX;
}

/* ---- TMD models ---- */
typedef struct {
    SVECTOR *vert_top; u_long n_vert;
    SVECTOR *normal_top; u_long n_normal;
    u_long *primitive_top; u_long n_primitive;
    long scale;
} TmdObj;

void GsMapModelingData(unsigned long *p) {
    uint32_t *h = (uint32_t *)p;
    if (h[0] & 1) return;
    uint32_t n = h[1];
    TmdObj *o = (TmdObj *)(h + 2);
    uintptr_t base = (uintptr_t)(h + 2);
    for (uint32_t i = 0; i < n; i++) {
        o[i].vert_top = (SVECTOR *)(base + (uintptr_t)o[i].vert_top);
        o[i].normal_top = (SVECTOR *)(base + (uintptr_t)o[i].normal_top);
        o[i].primitive_top = (u_long *)(base + (uintptr_t)o[i].primitive_top);
    }
    h[0] |= 1;
}
void GsLinkObject4(unsigned long tmd_base, GsDOBJ2 *objp, int n) {
    objp->tmd = (unsigned long *)(tmd_base + (unsigned long)n * sizeof(TmdObj));
}
void GsLinkObject5(unsigned long tmd_base, GsDOBJ5 *objp, int n) {
    objp->tmd = (unsigned long *)(tmd_base + (unsigned long)n * sizeof(TmdObj));
}

/* one TMD primitive -> a GPU packet */
typedef struct { uint8_t r, g, b; } RGB3;
static GsOT *cur_ot;
static int cur_shift, cur_light_off, cur_semi_rate, cur_alon, cur_backc;

static int facing(const int32_t *s, int n) {
    int x0 = (int16_t)s[0], y0 = (int16_t)(s[0] >> 16), x1 = (int16_t)s[1], y1 = (int16_t)(s[1] >> 16);
    int x2 = (int16_t)s[2], y2 = (int16_t)(s[2] >> 16);
    (void)n;
    return (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0) > 0;
}
/* no test against the screen: the field scrolls by moving the drawing offset (DR_OFFSET), so a model can be far
 * from the projection's center and still on screen (that test made the characters vanish while walking); the GPU
 * clips. Only triangles too large for the GPU (over 1023 x 511), which it drops, are dropped here */
static int offscreen(const int32_t *s, int n) {
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            int dx = (int16_t)s[i] - (int16_t)s[j], dy = (int16_t)(s[i] >> 16) - (int16_t)(s[j] >> 16);
            if (dx > 1023 || dx < -1023 || dy > 511 || dy < -511) return 1;
        }
    return 0;
}
static void light(const SVECTOR *norms, uint16_t ni, const RGB3 *in, RGB3 *out) {
    CVECTOR c = { in->r, in->g, in->b, 0 }, o;
    port_gte_ncc(&norms[ni], &c, &o);
    out->r = o.r; out->g = o.g; out->b = o.b;
}

/* one polygon to the GPU, subdividing it (GsDIV1..5 in the object's attribute: 2^n x 2^n pieces, in the model's
 * space) so that the pieces near or behind the camera are dropped instead of the whole polygon (the VS arena's floor
 * and walls) */
typedef struct { int x, y, z, u, v; RGB3 c; } PV;
typedef struct { int quad, smooth, tex, abe, tge, twosided; uint16_t clut, tpage; } PolyInfo;
static int cur_div;
static PV mid(const PV *a, const PV *b) {
    PV m;
    m.x = (a->x + b->x) >> 1; m.y = (a->y + b->y) >> 1; m.z = (a->z + b->z) >> 1;
    m.u = (a->u + b->u + 1) >> 1; m.v = (a->v + b->v + 1) >> 1;
    m.c.r = (uint8_t)((a->c.r + b->c.r) >> 1); m.c.g = (uint8_t)((a->c.g + b->c.g) >> 1); m.c.b = (uint8_t)((a->c.b + b->c.b) >> 1);
    return m;
}
static void emit_poly(const PV *v, const PolyInfo *pi, int level) {
    int nv = pi->quad ? 4 : 3;
    if (level > 0) {
        PV s[4];
        if (pi->quad) {   /* Z order: 0 1 / 2 3 */
            PV m01 = mid(&v[0], &v[1]), m02 = mid(&v[0], &v[2]), m13 = mid(&v[1], &v[3]), m23 = mid(&v[2], &v[3]);
            PV c = mid(&m02, &m13);
            s[0] = v[0]; s[1] = m01; s[2] = m02; s[3] = c; emit_poly(s, pi, level - 1);
            s[0] = m01; s[1] = v[1]; s[2] = c; s[3] = m13; emit_poly(s, pi, level - 1);
            s[0] = m02; s[1] = c; s[2] = v[2]; s[3] = m23; emit_poly(s, pi, level - 1);
            s[0] = c; s[1] = m13; s[2] = m23; s[3] = v[3]; emit_poly(s, pi, level - 1);
        } else {
            PV m01 = mid(&v[0], &v[1]), m12 = mid(&v[1], &v[2]), m02 = mid(&v[0], &v[2]);
            s[0] = v[0]; s[1] = m01; s[2] = m02; emit_poly(s, pi, level - 1);
            s[0] = m01; s[1] = v[1]; s[2] = m12; emit_poly(s, pi, level - 1);
            s[0] = m02; s[1] = m12; s[2] = v[2]; emit_poly(s, pi, level - 1);
            s[0] = m01; s[1] = m12; s[2] = m02; emit_poly(s, pi, level - 1);
        }
        return;
    }
    int32_t sxy[4];
    uint16_t sz[4];
    for (int i = 0; i < nv; i++) {
        SVECTOR p = { (short)v[i].x, (short)v[i].y, (short)v[i].z, 0 };
        port_gte_rtps_v(&p, &sxy[i], &sz[i], NULL);
        if ((long)sz[i] < near_clip) return;
    }
    int fac = pi->twosided || facing(sxy, nv);
    long zsum = 0;
    for (int i = 0; i < nv; i++) zsum += sz[i];
    int otz = (int)(zsum / nv) >> 2;
    if (!fac) return;
    if (offscreen(sxy, nv)) return;

    uint32_t *pk = (uint32_t *)GsOUT_PACKET_P;
    /* semi-transparency: the TMD's own (ABE bit, rate in its tpage), unless the object forces it (GsALON: every
     * polygon translucent at the attribute's rate). The VS arena's light beams are additive (rate 3) this way */
    int abe = pi->abe || cur_alon;
    uint32_t rate = cur_alon ? (uint32_t)cur_semi_rate : (uint32_t)(pi->tpage >> 5) & 3;
    uint32_t code = 0x20 | (pi->quad ? 0x08 : 0) | (pi->smooth ? 0x10 : 0) | (pi->tex ? 0x04 : 0) | (abe ? 0x02 : 0) | (pi->tge ? 0x01 : 0);
    int w = 1;
    for (int k = 0; k < nv; k++) {
        if (k == 0 || pi->smooth) pk[w++] = (uint32_t)v[k].c.r | v[k].c.g << 8 | (uint32_t)v[k].c.b << 16 | (k == 0 ? code << 24 : 0);
        pk[w++] = (uint32_t)sxy[k];
        if (pi->tex) {
            uint32_t extra = k == 0 ? (uint32_t)pi->clut << 16
                           : k == 1 ? (uint32_t)((pi->tpage & ~0x60u) | rate << 5) << 16 : 0;
            pk[w++] = (uint32_t)(v[k].u & 0xFF) | (uint32_t)(v[k].v & 0xFF) << 8 | extra;
        }
    }
    setlen(pk, w - 1);
    ot_add(cur_ot, otz >> cur_shift, pk);
    GsOUT_PACKET_P = (PACKET *)(pk + w);
}

static void sort_prim(const uint8_t *p, const TmdObj *obj) {
    uint8_t ilen = p[1], flag = p[2], mode = p[3];
    const uint8_t *d = p + 4;
    if ((mode & 0xE0) != 0x20) return;   /* only polygons (lines/sprites in TMD are not used by the game) */
    int quad = (mode & 0x08) != 0, gour = (mode & 0x10) != 0, tex = (mode & 0x04) != 0;
    /* the TMD's TGE bit (brightness off) is not used by libgs: the polygons are always tinted by their colour. The
     * PS1 shows it: "1P" of the VS result is pink (TGE=1 and a pink colour) and the arena keeps its baked shading */
    int abe = (mode & 0x02) != 0, tge = 0;
    int nolight = (flag & 1) != 0, twosided = (flag & 2) != 0, grad = (flag & 4) != 0;
    int nv = quad ? 4 : 3;
    uint16_t vi[4] = { 0 }, ni[4] = { 0 };
    RGB3 col[4];
    uint8_t uv[4][2] = { { 0 } };
    uint16_t clut = 0, tpage = 0;
    int ncols = 1;
    (void)ilen;

    if (tex) {
        uv[0][0] = d[0]; uv[0][1] = d[1]; clut = (uint16_t)(d[2] | d[3] << 8);
        uv[1][0] = d[4]; uv[1][1] = d[5]; tpage = (uint16_t)(d[6] | d[7] << 8);
        uv[2][0] = d[8]; uv[2][1] = d[9];
        d += 12;
        if (quad) { uv[3][0] = d[0]; uv[3][1] = d[1]; d += 4; }
        if (nolight) {   /* colours, then vertex indices */
            ncols = gour ? nv : 1;
            for (int i = 0; i < ncols; i++) { col[i].r = d[0]; col[i].g = d[1]; col[i].b = d[2]; d += 4; }
            const uint16_t *h = (const uint16_t *)d;
            for (int i = 0; i < nv; i++) vi[i] = h[i];
        } else {          /* normals (one or per vertex) with the vertices */
            col[0].r = col[0].g = col[0].b = 128;
            const uint16_t *h = (const uint16_t *)d;
            if (gour) for (int i = 0; i < nv; i++) { ni[i] = h[i * 2]; vi[i] = h[i * 2 + 1]; }
            else { ni[0] = h[0]; vi[0] = h[1]; for (int i = 1; i < nv; i++) vi[i] = h[i + 1]; }
        }
    } else {
        col[0].r = d[0]; col[0].g = d[1]; col[0].b = d[2];
        d += 4;
        if (nolight) {
            if (gour) { ncols = nv; for (int i = 1; i < nv; i++) { col[i].r = d[0]; col[i].g = d[1]; col[i].b = d[2]; d += 4; } }
            const uint16_t *h = (const uint16_t *)d;
            for (int i = 0; i < nv; i++) vi[i] = h[i];
        } else {
            if (grad) { ncols = nv; for (int i = 1; i < nv; i++) { col[i].r = d[0]; col[i].g = d[1]; col[i].b = d[2]; d += 4; } }
            const uint16_t *h = (const uint16_t *)d;
            if (gour) for (int i = 0; i < nv; i++) { ni[i] = h[i * 2]; vi[i] = h[i * 2 + 1]; }
            else { ni[0] = h[0]; vi[0] = h[1]; for (int i = 1; i < nv; i++) vi[i] = h[i + 1]; }
        }
    }

    /* colours: lit (per vertex for gouraud, one for flat), or as stored */
    RGB3 vc[4];
    int lit = !nolight && !cur_light_off;
    for (int i = 0; i < nv; i++) {
        const RGB3 *base = &col[ncols > 1 ? i : 0];
        if (lit) light(obj->normal_top, gour ? ni[i] : ni[0], base, &vc[i]);
        else vc[i] = *base;
        if (!gour && !(ncols > 1)) { for (int k = 1; k < nv; k++) vc[k] = vc[0]; break; }
    }
    if (!lit && !nolight) for (int i = 0; i < nv; i++) vc[i] = col[ncols > 1 ? i : 0];

    PV v[4];
    for (int i = 0; i < nv; i++) {
        const SVECTOR *sv = &obj->vert_top[vi[i]];
        v[i].x = sv->vx; v[i].y = sv->vy; v[i].z = sv->vz;
        v[i].u = uv[i][0]; v[i].v = uv[i][1]; v[i].c = vc[i];
    }
    PolyInfo pi;
    pi.quad = quad; pi.smooth = gour || ncols > 1; pi.tex = tex; pi.abe = abe; pi.tge = tge; pi.twosided = twosided;
    pi.clut = clut; pi.tpage = tpage;
    emit_poly(v, &pi, cur_div);
}

/* (ui/panel.c) the polygons of one TMD object, without drawing them: vertices, texture place and colour. The panel
 * draws a small flat-shaded picture of the partner with them. Same layout as sort_prim */
void port_tmd_polys(const void *tmdobj, void (*cb)(void *ctx, const PortTmdPoly *p), void *ctx) {
    const TmdObj *obj = (const TmdObj *)tmdobj;
    if (!obj || !obj->primitive_top) return;
    const uint8_t *p = (const uint8_t *)obj->primitive_top;
    for (u_long i = 0; i < obj->n_primitive; i++, p += 4 + p[1] * 4) {
        uint8_t flag = p[2], mode = p[3];
        const uint8_t *d = p + 4;
        if ((mode & 0xE0) != 0x20) continue;
        int quad = (mode & 0x08) != 0, gour = (mode & 0x10) != 0, tex = (mode & 0x04) != 0, nolight = flag & 1;
        PortTmdPoly q;
        memset(&q, 0, sizeof q);
        q.nv = quad ? 4 : 3;
        q.tex = tex;
        q.rgb[0] = q.rgb[1] = q.rgb[2] = 128;
        uint16_t vi[4] = { 0 };
        if (tex) {
            q.uv[0][0] = d[0]; q.uv[0][1] = d[1]; q.clut = (uint16_t)(d[2] | d[3] << 8);
            q.uv[1][0] = d[4]; q.uv[1][1] = d[5]; q.tpage = (uint16_t)(d[6] | d[7] << 8);
            q.uv[2][0] = d[8]; q.uv[2][1] = d[9];
            d += 12;
            if (quad) { q.uv[3][0] = d[0]; q.uv[3][1] = d[1]; d += 4; }
            if (nolight) {
                q.rgb[0] = d[0]; q.rgb[1] = d[1]; q.rgb[2] = d[2];
                d += 4 * (gour ? q.nv : 1);
                const uint16_t *h = (const uint16_t *)d;
                for (int k = 0; k < q.nv; k++) vi[k] = h[k];
            } else {
                const uint16_t *h = (const uint16_t *)d;
                if (gour) for (int k = 0; k < q.nv; k++) vi[k] = h[k * 2 + 1];
                else { vi[0] = h[1]; for (int k = 1; k < q.nv; k++) vi[k] = h[k + 1]; }
            }
        } else {
            q.rgb[0] = d[0]; q.rgb[1] = d[1]; q.rgb[2] = d[2];
            d += 4;
            int grad = (flag & 4) != 0;
            if (nolight) {
                if (gour) d += 4 * (q.nv - 1);
                const uint16_t *h = (const uint16_t *)d;
                for (int k = 0; k < q.nv; k++) vi[k] = h[k];
            } else {
                if (grad) d += 4 * (q.nv - 1);
                const uint16_t *h = (const uint16_t *)d;
                if (gour) for (int k = 0; k < q.nv; k++) vi[k] = h[k * 2 + 1];
                else { vi[0] = h[1]; for (int k = 1; k < q.nv; k++) vi[k] = h[k + 1]; }
            }
        }
        int bad = 0;
        for (int k = 0; k < q.nv; k++) { if (vi[k] >= obj->n_vert) bad = 1; else q.v[k] = (const int16_t *)&obj->vert_top[vi[k]]; }
        if (!bad) cb(ctx, &q);
    }
}

/* the size of a TMD primitive (header + ilen words) */
void GsSortObject4J(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch) {
    (void)scratch;
    if (!objp || !objp->tmd || (objp->attribute & GsDOFF)) return;
    const TmdObj *obj = (const TmdObj *)objp->tmd;
    cur_ot = ot;
    cur_shift = shift;
    cur_light_off = (objp->attribute & GsLOFF) != 0;
    cur_semi_rate = (int)((objp->attribute >> 28) & 3);
    cur_alon = (objp->attribute & GsALON) != 0;
    cur_backc = (objp->attribute & GsNBACKC) != 0;
    cur_div = (int)((objp->attribute >> 9) & 7);   /* GsDIV1..GsDIV5 */
    if (cur_div > 5) cur_div = 5;
    const uint8_t *p = (const uint8_t *)obj->primitive_top;
    for (u_long i = 0; i < obj->n_primitive; i++) {
        sort_prim(p, obj);
        p += 4 + p[1] * 4;
    }
}
void GsSortObject4(GsDOBJ2 *objp, GsOT *ot, int shift, u_long *scratch) { GsSortObject4J(objp, ot, shift, scratch); }

/* the per-type functions the game puts in GsFCALL4: GsSortObject4J above draws every type itself */
#define TMDFN(n) PACKET *n(void) { return GsOUT_PACKET_P; }
TMDFN(GsTMDfastF3L) TMDFN(GsTMDfastTF3L) TMDFN(GsTMDfastTF3NL) TMDFN(GsTMDfastTNF3) TMDFN(GsTMDfastG3L)
TMDFN(GsTMDfastTG3L) TMDFN(GsTMDfastTG3NL) TMDFN(GsTMDfastTNG3) TMDFN(GsTMDfastF4L) TMDFN(GsTMDfastTF4L)
TMDFN(GsTMDfastTF4NL) TMDFN(GsTMDfastTNF4) TMDFN(GsTMDfastG4L) TMDFN(GsTMDfastTG4L) TMDFN(GsTMDfastTG4NL)
TMDFN(GsTMDfastTNG4) TMDFN(GsTMDdivTF4L) TMDFN(GsTMDdivTF4NL) TMDFN(GsTMDdivTF3NL) TMDFN(GsTMDdivTG4NL)
TMDFN(GsTMDdivTG3NL) TMDFN(GsTMDdivTNG4) TMDFN(GsTMDdivTNG3) TMDFN(GsTMDdivTNF4) TMDFN(GsTMDdivTNF3)
TMDFN(GsTMDfastF4NL) TMDFN(GsTMDfastNF4) TMDFN(GsTMDdivTF4NL2) TMDFN(GsTMDdivF3L) TMDFN(GsTMDdivTF3L)
