/* La GTE (el coprocesador de geometría de la PS1) y las funciones de libgte que la usan, en C.
 *
 * Registros que el juego usa: la matriz de rotación RT (3x3, punto fijo 4.12), la traslación TR, el desplazamiento
 * de pantalla OFX/OFY (16.16), la distancia de proyección H, la matriz de luces L, la de colores de luz LC y el
 * color de fondo BK. RTPS/RTPT hacen lo mismo que el hardware: rotar y trasladar, dividir por la profundidad
 * (con la saturación de cada paso) y guardar la posición en pantalla (SXY) y la profundidad (SZ).
 * Las tablas de seno/coseno son de 4096 pasos por vuelta, en punto fijo 4.12, como rsin/rcos de la PsyQ. */
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "port.h"
#include <libgte.h>

typedef struct {
    int16_t rt[3][3];
    int32_t tr[3];
    int16_t l[3][3];
    int16_t lc[3][3];
    int32_t bk[3];
    int32_t fc[3];
    int32_t ofx, ofy;
    uint16_t h;
    int16_t dqa;
    int32_t dqb;
    int16_t zsf3, zsf4;
    int16_t v[3][3];       /* V0..V2 */
    int32_t sxy[4];        /* la FIFO de posiciones en pantalla: [0..2] SXY0..2, [3] SXYP */
    uint16_t sz[4];        /* SZ0..SZ3 */
    int32_t ir[4];
    int32_t mac0;
    int32_t otz;
    int32_t lzcs, lzcr;
    uint32_t flag;
} Gte;
static Gte g;

/* ---- registros ---- */
void InitGeom(void) {
    memset(&g, 0, sizeof g);
    g.zsf3 = 0x155; g.zsf4 = 0x100;
    g.h = 1000;
    g.dqa = -0x1062; g.dqb = 0x1400000;
}
void SetRotMatrix(MATRIX *m) { memcpy(g.rt, m->m, sizeof g.rt); }
void SetLightMatrix(MATRIX *m) { memcpy(g.l, m->m, sizeof g.l); }
void ReadLightMatrix(MATRIX *m) { memcpy(m->m, g.l, sizeof g.l); }
void SetColorMatrix(MATRIX *m) { memcpy(g.lc, m->m, sizeof g.lc); }
void SetTransMatrix(MATRIX *m) { g.tr[0] = m->t[0]; g.tr[1] = m->t[1]; g.tr[2] = m->t[2]; }
void SetBackColor(long r, long gg, long b) { g.bk[0] = (int32_t)r << 4; g.bk[1] = (int32_t)gg << 4; g.bk[2] = (int32_t)b << 4; }
void SetFarColor(long r, long gg, long b) { g.fc[0] = (int32_t)r << 4; g.fc[1] = (int32_t)gg << 4; g.fc[2] = (int32_t)b << 4; }
void SetGeomOffset(long ofx, long ofy) { g.ofx = (int32_t)ofx << 16; g.ofy = (int32_t)ofy << 16; }
void SetGeomScreen(long h) { g.h = (uint16_t)h; }
void SetFogNear(long a, long h) {
    /* DQA/DQB so that the depth cue is 0 at distance a (as libgte) */
    long dqa = -((a * h) << 8) / (h ? h : 1) / (a ? a : 1);
    (void)dqa;
    g.dqa = (int16_t)(-(0x1000 * 0x100) / (a ? a : 1));
    g.dqb = 0x1400000;
}
void SetFogNearFar(long a, long b, long h) {
    if (b == a) return;
    g.dqa = (int16_t)((-a * b / (b - a)) * 0x100 / (h ? h : 1));
    g.dqb = (int32_t)(b * 0x1000000 / (b - a));
}

static MATRIX mstack[20];
static int msp;
void PushMatrix(void) {
    if (msp < 20) { memcpy(mstack[msp].m, g.rt, sizeof g.rt); memcpy(mstack[msp].t, g.tr, sizeof g.tr); msp++; }
}
void PopMatrix(void) {
    if (msp > 0) { msp--; memcpy(g.rt, mstack[msp].m, sizeof g.rt); memcpy(g.tr, mstack[msp].t, sizeof g.tr); }
}

/* ---- saturations ---- */
static inline int32_t lim(int64_t v, int32_t lo, int32_t hi, uint32_t fl) {
    if (v < lo) { g.flag |= fl; return lo; }
    if (v > hi) { g.flag |= fl; return hi; }
    return (int32_t)v;
}

/* one perspective transform of v (RTPS's step), into the FIFO */
static void rtp(const int16_t *v, int last) {
    int64_t m1 = ((int64_t)g.tr[0] << 12) + g.rt[0][0] * v[0] + g.rt[0][1] * v[1] + g.rt[0][2] * v[2];
    int64_t m2 = ((int64_t)g.tr[1] << 12) + g.rt[1][0] * v[0] + g.rt[1][1] * v[1] + g.rt[1][2] * v[2];
    int64_t m3 = ((int64_t)g.tr[2] << 12) + g.rt[2][0] * v[0] + g.rt[2][1] * v[1] + g.rt[2][2] * v[2];
    m1 >>= 12; m2 >>= 12; m3 >>= 12;
    g.ir[1] = lim(m1, -0x8000, 0x7FFF, 1u << 24);
    g.ir[2] = lim(m2, -0x8000, 0x7FFF, 1u << 23);
    g.ir[3] = lim(m3, -0x8000, 0x7FFF, 1u << 22);
    /* FIFO */
    g.sz[0] = g.sz[1]; g.sz[1] = g.sz[2]; g.sz[2] = g.sz[3];
    g.sz[3] = (uint16_t)lim(m3, 0, 0xFFFF, 1u << 18);
    uint32_t q;
    if (g.sz[3] > g.h / 2) {
        q = (uint32_t)((((uint64_t)g.h << 17) / g.sz[3] + 1) >> 1);
        if (q > 0x1FFFF) { q = 0x1FFFF; g.flag |= 1u << 17; }
    } else { q = 0x1FFFF; g.flag |= 1u << 17; }
    int64_t sx = ((int64_t)q * g.ir[1] + g.ofx) >> 16;
    int64_t sy = ((int64_t)q * g.ir[2] + g.ofy) >> 16;
    int32_t x = lim(sx, -0x400, 0x3FF, 1u << 14), y = lim(sy, -0x400, 0x3FF, 1u << 13);
    g.sxy[0] = g.sxy[1]; g.sxy[1] = g.sxy[2];
    g.sxy[2] = (int32_t)((uint32_t)(uint16_t)x | (uint32_t)(uint16_t)y << 16);
    g.sxy[3] = g.sxy[2];
    if (last) {
        int64_t mac0 = (int64_t)q * g.dqa + g.dqb;
        g.mac0 = (int32_t)mac0;
        g.ir[0] = lim(mac0 >> 12, 0, 0x1000, 1u << 12);
    }
}

void port_gte_ldv0(const void *v) { memcpy(g.v[0], v, 6); }
void port_gte_ldv3(const void *a, const void *b, const void *c) { memcpy(g.v[0], a, 6); memcpy(g.v[1], b, 6); memcpy(g.v[2], c, 6); }
void port_gte_rtps(void) { g.flag = 0; rtp(g.v[0], 1); }
void port_gte_rtpt(void) { g.flag = 0; rtp(g.v[0], 0); rtp(g.v[1], 0); rtp(g.v[2], 1); }
void port_gte_stsxy(void *p) { memcpy(p, &g.sxy[2], 4); }
void port_gte_stsxy3(void *a, void *b, void *c) { memcpy(a, &g.sxy[0], 4); memcpy(b, &g.sxy[1], 4); memcpy(c, &g.sxy[2], 4); }
static int32_t avsz3(void) {
    int64_t m = (int64_t)g.zsf3 * (g.sz[1] + g.sz[2] + g.sz[3]);
    g.mac0 = (int32_t)m;
    return g.otz = lim(m >> 12, 0, 0xFFFF, 1u << 18);
}
static int32_t avsz4(void) {
    int64_t m = (int64_t)g.zsf4 * (g.sz[0] + g.sz[1] + g.sz[2] + g.sz[3]);
    g.mac0 = (int32_t)m;
    return g.otz = lim(m >> 12, 0, 0xFFFF, 1u << 18);
}
void port_gte_stszotz(void *p) { int32_t z = g.sz[3] >> 2; memcpy(p, &z, 4); }   /* SZ3 / 4 */
void port_gte_ldlzc(int v) { g.lzcs = v; }
void port_gte_stlzc(void *p) {
    uint32_t x = (uint32_t)g.lzcs;
    if ((int32_t)x < 0) x = ~x;
    int32_t n = x ? __builtin_clz(x) : 32;
    memcpy(p, &n, 4);
}
static int32_t nclip(void) {
    int16_t x0 = (int16_t)g.sxy[0], y0 = (int16_t)(g.sxy[0] >> 16), x1 = (int16_t)g.sxy[1], y1 = (int16_t)(g.sxy[1] >> 16);
    int16_t x2 = (int16_t)g.sxy[2], y2 = (int16_t)(g.sxy[2] >> 16);
    return g.mac0 = x0 * y1 + x1 * y2 + x2 * y0 - x0 * y2 - x1 * y0 - x2 * y1;
}

/* ---- libgte ---- */
long RotTransPers(SVECTOR *v, long *sxy, long *p, long *flag) {
    g.flag = 0;
    rtp(&v->vx, 1);
    *sxy = g.sxy[2];
    *p = g.ir[0];
    *flag = (long)g.flag;
    return g.sz[3] >> 2;
}
long RotTransPers3(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, long *s0, long *s1, long *s2, long *p, long *flag) {
    g.flag = 0;
    rtp(&v0->vx, 0); rtp(&v1->vx, 0); rtp(&v2->vx, 1);
    *s0 = g.sxy[0]; *s1 = g.sxy[1]; *s2 = g.sxy[2];
    *p = g.ir[0];
    *flag = (long)g.flag;
    return avsz3();
}
long RotTransPers4(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, SVECTOR *v3, long *s0, long *s1, long *s2, long *s3,
                   long *p, long *flag) {
    g.flag = 0;
    rtp(&v0->vx, 0); rtp(&v1->vx, 0); rtp(&v2->vx, 1);
    *s0 = g.sxy[0]; *s1 = g.sxy[1]; *s2 = g.sxy[2];
    rtp(&v3->vx, 1);
    *s3 = g.sxy[2];
    *p = g.ir[0];
    *flag = (long)g.flag;
    return avsz4();
}
long RotNclip3(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, long *s0, long *s1, long *s2, long *p, long *otz, long *flag) {
    g.flag = 0;
    rtp(&v0->vx, 0); rtp(&v1->vx, 0); rtp(&v2->vx, 1);
    long n = nclip();
    *s0 = g.sxy[0]; *s1 = g.sxy[1]; *s2 = g.sxy[2];
    *p = g.ir[0];
    *otz = avsz3();
    *flag = (long)g.flag;
    return n;
}
long RotNclip4(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, SVECTOR *v3, long *s0, long *s1, long *s2, long *s3,
               long *p, long *otz, long *flag) {
    g.flag = 0;
    rtp(&v0->vx, 0); rtp(&v1->vx, 0); rtp(&v2->vx, 1);
    long n = nclip();
    *s0 = g.sxy[0]; *s1 = g.sxy[1]; *s2 = g.sxy[2];
    if (n > 0) {   /* the 4th vertex only for a front face, as libgte */
        rtp(&v3->vx, 1);
        *s3 = g.sxy[2];
        *otz = avsz4();
    }
    *p = g.ir[0];
    *flag = (long)g.flag;
    return n;
}

/* ---- matrices ---- */
/* the vector goes into the GTE before anything is written: the game passes the same vector as input and output
 * (BTL_addAuraProjectile: the shot of a "flat" Digimon went the wrong way) */
VECTOR *ApplyMatrix(MATRIX *m, SVECTOR *v, VECTOR *r) {
    int32_t x = v->vx, y = v->vy, z = v->vz;
    r->vx = (long)(((int64_t)m->m[0][0] * x + (int64_t)m->m[0][1] * y + (int64_t)m->m[0][2] * z) >> 12);
    r->vy = (long)(((int64_t)m->m[1][0] * x + (int64_t)m->m[1][1] * y + (int64_t)m->m[1][2] * z) >> 12);
    r->vz = (long)(((int64_t)m->m[2][0] * x + (int64_t)m->m[2][1] * y + (int64_t)m->m[2][2] * z) >> 12);
    return r;
}
static short sat16(int64_t a) { return (short)(a > 32767 ? 32767 : a < -32768 ? -32768 : a); }   /* the IR registers */
SVECTOR *ApplyMatrixSV(MATRIX *m, SVECTOR *v, SVECTOR *r) {
    int32_t x = v->vx, y = v->vy, z = v->vz;
    r->vx = sat16(((int64_t)m->m[0][0] * x + (int64_t)m->m[0][1] * y + (int64_t)m->m[0][2] * z) >> 12);
    r->vy = sat16(((int64_t)m->m[1][0] * x + (int64_t)m->m[1][1] * y + (int64_t)m->m[1][2] * z) >> 12);
    r->vz = sat16(((int64_t)m->m[2][0] * x + (int64_t)m->m[2][1] * y + (int64_t)m->m[2][2] * z) >> 12);
    return r;
}
/* a long vector through the GTE's IR registers: split in 15-bit halves as the library does */
static int32_t mul_lv(const short *row, const long *v) {
    int64_t s = (int64_t)row[0] * v[0] + (int64_t)row[1] * v[1] + (int64_t)row[2] * v[2];
    return (int32_t)(s >> 12);
}
VECTOR *ApplyMatrixLV(MATRIX *m, VECTOR *v, VECTOR *r) {
    long in[3] = { v->vx, v->vy, v->vz };
    long o0 = mul_lv(m->m[0], in), o1 = mul_lv(m->m[1], in), o2 = mul_lv(m->m[2], in);
    r->vx = o0; r->vy = o1; r->vz = o2;
    return r;
}
VECTOR *ApplyTransposeMatrixLV(MATRIX *m, VECTOR *v, VECTOR *r) {
    long in[3] = { v->vx, v->vy, v->vz };
    short c0[3] = { m->m[0][0], m->m[1][0], m->m[2][0] }, c1[3] = { m->m[0][1], m->m[1][1], m->m[2][1] },
          c2[3] = { m->m[0][2], m->m[1][2], m->m[2][2] };
    long o0 = mul_lv(c0, in), o1 = mul_lv(c1, in), o2 = mul_lv(c2, in);
    r->vx = o0; r->vy = o1; r->vz = o2;
    return r;
}
static void mul33(const short a[3][3], const short b[3][3], short out[3][3]) {
    short t[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            t[i][j] = (short)((a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j]) >> 12);
    memcpy(out, t, sizeof t);
}
MATRIX *MulMatrix0(MATRIX *m0, MATRIX *m1, MATRIX *m2) { mul33(m0->m, m1->m, m2->m); return m2; }
MATRIX *MulMatrix(MATRIX *m0, MATRIX *m1) { mul33(m0->m, m1->m, m0->m); return m0; }
MATRIX *MulMatrix2(MATRIX *m0, MATRIX *m1) { mul33(m0->m, m1->m, m1->m); return m1; }
/* m2 = m0 * m1, with m2.t = m0.m * m1.t + m0.t */
MATRIX *CompMatrix(MATRIX *m0, MATRIX *m1, MATRIX *m2) {
    long t[3] = { m1->t[0], m1->t[1], m1->t[2] };
    long r0 = mul_lv(m0->m[0], t) + m0->t[0], r1 = mul_lv(m0->m[1], t) + m0->t[1], r2 = mul_lv(m0->m[2], t) + m0->t[2];
    mul33(m0->m, m1->m, m2->m);
    m2->t[0] = r0; m2->t[1] = r1; m2->t[2] = r2;
    return m2;
}
MATRIX *TransMatrix(MATRIX *m, VECTOR *v) { m->t[0] = v->vx; m->t[1] = v->vy; m->t[2] = v->vz; return m; }
MATRIX *ScaleMatrix(MATRIX *m, VECTOR *v) {
    long s[3] = { v->vx, v->vy, v->vz };
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) m->m[i][j] = (short)((m->m[i][j] * s[j]) >> 12);
    return m;
}
MATRIX *TransposeMatrix(MATRIX *m0, MATRIX *m1) {
    MATRIX t;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t.m[i][j] = m0->m[j][i];
    memcpy(m1->m, t.m, sizeof t.m);
    return m1;
}

/* ---- sine / cosine: 4096 steps per turn, 4.12 ---- */
static short sin_tbl[4096];
static void sin_init(void) {
    if (sin_tbl[1024]) return;
    for (int i = 0; i < 4096; i++) sin_tbl[i] = (short)lround(sin(i * (2.0 * M_PI / 4096.0)) * 4096.0);
}
int rsin(int a) { sin_init(); return sin_tbl[a & 4095]; }
int rcos(int a) { sin_init(); return sin_tbl[(a + 1024) & 4095]; }

static void axis(int which, int a, short m[3][3]) {
    int s = rsin(a), c = rcos(a);
    memset(m, 0, 18);
    switch (which) {
    case 0: m[0][0] = 4096; m[1][1] = (short)c; m[1][2] = (short)-s; m[2][1] = (short)s; m[2][2] = (short)c; break;
    case 1: m[1][1] = 4096; m[0][0] = (short)c; m[0][2] = (short)s; m[2][0] = (short)-s; m[2][2] = (short)c; break;
    default: m[2][2] = 4096; m[0][0] = (short)c; m[0][1] = (short)-s; m[1][0] = (short)s; m[1][1] = (short)c; break;
    }
}
/* RotMatrix = Rx * Ry * Rz (rotates about Z, then Y, then X) */
static MATRIX *rot3(SVECTOR *r, MATRIX *m, int a, int b, int c) {
    short A[3][3], B[3][3], C[3][3];
    const short ang[3] = { r->vx, r->vy, r->vz };
    axis(a, ang[a], A); axis(b, ang[b], B); axis(c, ang[c], C);
    mul33(A, B, A);
    mul33(A, C, m->m);
    return m;
}
MATRIX *RotMatrix(SVECTOR *r, MATRIX *m) { return rot3(r, m, 0, 1, 2); }
MATRIX *RotMatrixYXZ(SVECTOR *r, MATRIX *m) { return rot3(r, m, 1, 0, 2); }
MATRIX *RotMatrixZYX(SVECTOR *r, MATRIX *m) { return rot3(r, m, 2, 1, 0); }
MATRIX *RotMatrixX(long r, MATRIX *m) { short A[3][3]; axis(0, (int)r, A); mul33(A, m->m, m->m); return m; }
MATRIX *RotMatrixY(long r, MATRIX *m) { short A[3][3]; axis(1, (int)r, A); mul33(A, m->m, m->m); return m; }
MATRIX *RotMatrixZ(long r, MATRIX *m) { short A[3][3]; axis(2, (int)r, A); mul33(A, m->m, m->m); return m; }

long SquareRoot0(long a) {
    if (a <= 0) return 0;
    long r = (long)sqrt((double)a);
    while (r * r > a) r--;
    while ((r + 1) * (r + 1) <= a) r++;
    return r;
}
long SquareRoot12(long a) { return SquareRoot0(a) << 6; }

/* atan2 in 4096 steps per turn */
long ratan2(long y, long x) {
    if (x == 0 && y == 0) return 0;
    double a = atan2((double)y, (double)x) * (4096.0 / (2.0 * M_PI));
    return (long)lround(a);
}

/* ---- lighting: NCCS (normal -> light -> colour * the vertex colour) ---- */
static void ncc(const SVECTOR *n, const CVECTOR *in, CVECTOR *out) {
    int32_t l[3], c[3];
    for (int i = 0; i < 3; i++) {
        int64_t s = (int64_t)g.l[i][0] * n->vx + (int64_t)g.l[i][1] * n->vy + (int64_t)g.l[i][2] * n->vz;
        l[i] = lim(s >> 12, 0, 0x7FFF, 0);
    }
    for (int i = 0; i < 3; i++) {
        int64_t s = ((int64_t)g.bk[i] << 12) + (int64_t)g.lc[i][0] * l[0] + (int64_t)g.lc[i][1] * l[1] + (int64_t)g.lc[i][2] * l[2];
        c[i] = lim(s >> 12, 0, 0x7FFF, 0);
    }
    const uint8_t rgb[3] = { in->r, in->g, in->b };
    uint8_t o[3];
    for (int i = 0; i < 3; i++) {
        int32_t v = ((int32_t)rgb[i] * c[i]) >> 12;   /* (rgb << 4) * ir >> 12, then >> 4: 4096 = unchanged */
        o[i] = (uint8_t)lim(v, 0, 255, 0);
    }
    out->r = o[0]; out->g = o[1]; out->b = o[2]; out->cd = in->cd;
}
void NormalColorCol(SVECTOR *v0, CVECTOR *v1, CVECTOR *v2) { ncc(v0, v1, v2); }
void NormalColorCol3(SVECTOR *v0, SVECTOR *v1, SVECTOR *v2, CVECTOR *v3, CVECTOR *v4, CVECTOR *v5, CVECTOR *v6) {
    ncc(v0, v3, v4); ncc(v1, v3, v5); ncc(v2, v3, v6);
}
void NormalColor(SVECTOR *v0, CVECTOR *v1) { CVECTOR w = { 128, 128, 128, 0 }; ncc(v0, &w, v1); }

/* for libgs */
void port_gte_rtps_v(const SVECTOR *v, int32_t *sxy, uint16_t *sz, int32_t *ir0) {
    g.flag = 0; rtp(&v->vx, 1); *sxy = g.sxy[2]; *sz = g.sz[3]; if (ir0) *ir0 = g.ir[0];
}
uint32_t port_gte_flag(void) { return g.flag; }
void port_gte_ncc(const SVECTOR *n, const CVECTOR *in, CVECTOR *out) { ncc(n, in, out); }
