/* El chip de sonido de la PS1 (SPU), en software: 512 KB de memoria de muestras, 24 voces que leen muestras ADPCM
 * (bloques de 16 bytes con 28 muestras comprimidas), con su altura (pitch), su envolvente ADSR (ataque, caída,
 * sostenido, liberación) y su volumen izquierdo/derecho. spu_mix las mezcla a 44100 Hz estéreo.
 *
 * Lo usa snd/libsnd.c (las funciones Ss* del juego) y lo llama la salida de audio del sistema (rt/audio3ds.c en la
 * 3DS; en el arnés de PC, host.c). Todo cambio de voces y la mezcla van bajo spu_lock. */
#include <string.h>
#include "spu.h"

uint8_t spu_ram[SPU_RAM_SIZE];
SpuVoice spu_voices[SPU_VOICES];

static const int f0[5] = { 0, 60, 115, 98, 122 }, f1[5] = { 0, 0, -52, -55, -60 };

/* decodes the voice's current 16-byte block into v->buf (28 samples) */
static void decode_block(SpuVoice *v) {
    const uint8_t *b = &spu_ram[v->addr & (SPU_RAM_SIZE - 16)];
    int shift = b[0] & 15, filt = (b[0] >> 4) & 7;
    if (shift > 12) shift = 9;
    if (filt > 4) filt = 0;
    v->flags = b[1];
    if (v->flags & 4) v->repeat = v->addr;   /* loop start */
    for (int i = 0; i < 28; i++) {
        int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        int s = (int16_t)(nib << 12) >> shift;
        s += (v->old * f0[filt] + v->older * f1[filt] + 32) >> 6;
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        v->older = v->old;
        v->old = s;
        v->buf[i] = (int16_t)s;
    }
}

/* ---- envelope (ADSR), as the hardware does it: a level 0..0x7FFF that moves in steps every so many samples ---- */
static void env_set(SpuVoice *v, int increase, int exponential, int shift, int step) {
    v->e_inc = increase;
    v->e_exp = exponential;
    int s = shift - 11;
    v->e_cycles = s > 0 ? 1 << s : 1;
    int st = increase ? 7 - step : -8 + step;
    v->e_step = s < 0 ? st << -s : st;
    v->e_count = 0;
}
static void env_phase(SpuVoice *v, int phase) {
    v->phase = phase;
    uint16_t a1 = v->adsr1, a2 = v->adsr2;
    switch (phase) {
    case ENV_ATTACK: env_set(v, 1, a1 >> 15, (a1 >> 10) & 31, (a1 >> 8) & 3); break;
    case ENV_DECAY: env_set(v, 0, 1, (a1 >> 4) & 15, 0); break;
    case ENV_SUSTAIN: env_set(v, !((a2 >> 14) & 1), a2 >> 15, (a2 >> 8) & 31, (a2 >> 6) & 3); break;
    case ENV_RELEASE: env_set(v, 0, (a2 >> 5) & 1, a2 & 31, 0); break;
    default: break;
    }
}
static void env_tick(SpuVoice *v) {
    if (v->phase == ENV_OFF) return;
    if (++v->e_count < v->e_cycles * ((v->e_exp && v->e_inc && v->level > 0x6000) ? 4 : 1)) return;
    v->e_count = 0;
    int step = v->e_step;
    if (v->e_exp && !v->e_inc) step = (step * v->level) >> 15;
    int l = v->level + step;
    if (l > 0x7FFF) l = 0x7FFF;
    if (l < 0) l = 0;
    v->level = l;
    switch (v->phase) {
    case ENV_ATTACK: if (l >= 0x7FFF) env_phase(v, ENV_DECAY); break;
    case ENV_DECAY: if (l <= (((v->adsr1 & 15) + 1) * 0x800)) env_phase(v, ENV_SUSTAIN); break;
    case ENV_RELEASE: if (l == 0) { v->phase = ENV_OFF; v->on = 0; } break;
    default: break;
    }
}

#include <stdio.h>
#include <stdlib.h>
extern volatile uint32_t port_vsync_count;
static unsigned port_vsync_count_dbg(void) { return port_vsync_count; }
void spu_key_on(int n) {
    SpuVoice *v = &spu_voices[n];
    { static int dbg = -1; if (dbg < 0) dbg = getenv("SPULOG") != NULL;
      if (dbg) fprintf(stderr, "KON %d addr %05x pitch %04x adsr %04x %04x vol %04x %04x seq %d f %u\n", n, (unsigned)v->start, (unsigned)v->pitch, v->adsr1, v->adsr2, v->vol_l, v->vol_r, v->seq, port_vsync_count_dbg()); }
    v->addr = v->start;
    v->repeat = v->start;
    v->pos = 0;
    v->old = v->older = 0;
    v->level = 0;
    v->on = 1;
    v->keyed = 1;
    v->age = 0;
    decode_block(v);
    v->prev = 0;
    env_phase(v, ENV_ATTACK);
}
void spu_key_off(int n) {
    SpuVoice *v = &spu_voices[n];
    v->keyed = 0;
    if (v->on && v->phase != ENV_RELEASE) env_phase(v, ENV_RELEASE);
}

/* the status SpuGetKeyStatus reports: 1 on, 0 off, 2 on with the envelope at 0, 3 off but still sounding */
int spu_status(int n) {
    SpuVoice *v = &spu_voices[n];
    int sounding = v->on && v->level > 0;
    if (v->keyed) return sounding || v->phase == ENV_ATTACK ? 1 : 2;
    return sounding ? 3 : 0;
}

/* ---- reverb (psx-spx's formula; the game only uses the "Studio Medium" preset). It runs at 22050 Hz on its own
 * work area (on the PS1 the top of the sound RAM; here a separate buffer, so it can never touch the samples).
 * Registers in 8-byte units, addresses relative to the current position, wrapping inside the area. ---- */
enum { dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1,
       mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF,
       mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN };
static const uint16_t studio_medium[32] = {
    0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0, 0x5280, 0x4EC0, 0x0904, 0x076B, 0x0824, 0x065F,
    0x07A2, 0x0616, 0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305, 0x0462, 0x02B7, 0x042F, 0x0265, 0x0264, 0x01B2,
    0x0100, 0x0080, 0x8000, 0x8000,
};
#define RV_SIZE (0x4840 / 2)    /* samples */
static int16_t rv_buf[RV_SIZE];
static int rv_on, rv_pos, rv_depth_l, rv_depth_r;
static int32_t rv_reg[32];      /* volumes as signed; addresses in samples */
static int rv_in_l, rv_in_r, rv_half, rv_out_l, rv_out_r, rv_prev_l, rv_prev_r;
void spu_reverb(int on, int depth_l, int depth_r) {
    for (int i = 0; i < 32; i++) {
        int is_vol = i == vIIR || (i >= vCOMB1 && i <= vAPF2) || i >= vLIN;
        rv_reg[i] = is_vol ? (int16_t)studio_medium[i] : studio_medium[i] * 4;   /* x8 bytes = x4 samples */
    }
    if (on && !rv_on) { memset(rv_buf, 0, sizeof rv_buf); rv_pos = 0; }
    rv_on = on; rv_depth_l = depth_l; rv_depth_r = depth_r;
}
/* (no division: the 3DS's processor has none, and this runs 40 times per reverb sample) */
static inline int16_t *rv_at(int ofs) {
    int i = rv_pos + ofs;
    if (i >= RV_SIZE) i -= RV_SIZE;
    else if (i < 0) i += RV_SIZE;
    return &rv_buf[i];
}
static inline int sat(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
#define M(a, b) (((a) * (b)) >> 15)
static void reverb_step(int in_l, int in_r, int *out_l, int *out_r) {
    int32_t *r = rv_reg;
    int Lin = M(in_l, r[vLIN]), Rin = M(in_r, r[vRIN]);
    int ls = *rv_at(r[mLSAME] - 1), rs = *rv_at(r[mRSAME] - 1), ld = *rv_at(r[mLDIFF] - 1), rd = *rv_at(r[mRDIFF] - 1);
    *rv_at(r[mLSAME]) = (int16_t)sat(M(sat(Lin + M(*rv_at(r[dLSAME]), r[vWALL]) - ls), r[vIIR]) + ls);
    *rv_at(r[mRSAME]) = (int16_t)sat(M(sat(Rin + M(*rv_at(r[dRSAME]), r[vWALL]) - rs), r[vIIR]) + rs);
    *rv_at(r[mLDIFF]) = (int16_t)sat(M(sat(Lin + M(*rv_at(r[dRDIFF]), r[vWALL]) - ld), r[vIIR]) + ld);
    *rv_at(r[mRDIFF]) = (int16_t)sat(M(sat(Rin + M(*rv_at(r[dLDIFF]), r[vWALL]) - rd), r[vIIR]) + rd);
    int L = M(r[vCOMB1], *rv_at(r[mLCOMB1])) + M(r[vCOMB2], *rv_at(r[mLCOMB2])) + M(r[vCOMB3], *rv_at(r[mLCOMB3])) + M(r[vCOMB4], *rv_at(r[mLCOMB4]));
    int R = M(r[vCOMB1], *rv_at(r[mRCOMB1])) + M(r[vCOMB2], *rv_at(r[mRCOMB2])) + M(r[vCOMB3], *rv_at(r[mRCOMB3])) + M(r[vCOMB4], *rv_at(r[mRCOMB4]));
    int a;
    a = *rv_at(r[mLAPF1] - r[dAPF1]); L = sat(L - M(r[vAPF1], a)); *rv_at(r[mLAPF1]) = (int16_t)L; L = sat(M(L, r[vAPF1]) + a);
    a = *rv_at(r[mRAPF1] - r[dAPF1]); R = sat(R - M(r[vAPF1], a)); *rv_at(r[mRAPF1]) = (int16_t)R; R = sat(M(R, r[vAPF1]) + a);
    a = *rv_at(r[mLAPF2] - r[dAPF2]); L = sat(L - M(r[vAPF2], a)); *rv_at(r[mLAPF2]) = (int16_t)L; L = sat(M(L, r[vAPF2]) + a);
    a = *rv_at(r[mRAPF2] - r[dAPF2]); R = sat(R - M(r[vAPF2], a)); *rv_at(r[mRAPF2]) = (int16_t)R; R = sat(M(R, r[vAPF2]) + a);
    *out_l = M(L, rv_depth_l);
    *out_r = M(R, rv_depth_r);
    if (++rv_pos == RV_SIZE) rv_pos = 0;
}
/* adds the reverb to n stereo samples of the dry mix (44100 Hz: the reverb takes every pair as one 22050 Hz sample) */
static void reverb_mix(int32_t *acc, const int32_t *racc, int n) {
    for (int i = 0; i < n; i++) {
        int l = racc[i * 2], r = racc[i * 2 + 1];   /* only the voices with reverb (the tone's mode, like the PS1) */
        rv_in_l += l; rv_in_r += r;
        if (++rv_half == 2) {
            rv_half = 0;
            rv_prev_l = rv_out_l; rv_prev_r = rv_out_r;
            reverb_step(sat(rv_in_l >> 1), sat(rv_in_r >> 1), &rv_out_l, &rv_out_r);
            rv_in_l = rv_in_r = 0;
            acc[i * 2] += (rv_prev_l + rv_out_l) >> 1;   /* the in-between sample */
            acc[i * 2 + 1] += (rv_prev_r + rv_out_r) >> 1;
        } else {
            acc[i * 2] += rv_out_l;
            acc[i * 2 + 1] += rv_out_r;
        }
    }
}

void spu_mix(int16_t *out, int frames, int master_l, int master_r) {
    static int32_t acc[2 * 1024], racc[2 * 1024];
    while (frames > 0) {
        int n = frames > 1024 ? 1024 : frames;
        memset(acc, 0, (size_t)n * 8);
        if (rv_on) memset(racc, 0, (size_t)n * 8);
        for (int k = 0; k < SPU_VOICES; k++) {
            SpuVoice *v = &spu_voices[k];
            if (!v->on) continue;
            v->age += n;
            for (int i = 0; i < n; i++) {
                /* linear interpolation between the previous and the current sample */
                int idx = (int)(v->pos >> 12);
                int cur = v->buf[idx], prv = idx ? v->buf[idx - 1] : v->prev;
                int s = prv + (((cur - prv) * (int)(v->pos & 0xFFF)) >> 12);
                s = (s * v->level) >> 15;
                int sl = (s * v->vol_l) >> 14, sr = (s * v->vol_r) >> 14;
                acc[i * 2] += sl;
                acc[i * 2 + 1] += sr;
                if (v->reverb && rv_on) { racc[i * 2] += sl; racc[i * 2 + 1] += sr; }
                env_tick(v);
                v->pos += v->pitch;
                while (v->pos >= 28u << 12) {   /* next block */
                    v->pos -= 28u << 12;
                    v->prev = v->buf[27];
                    if (v->flags & 1) {          /* loop end: repeat, or stop if the block does not loop */
                        v->addr = v->repeat;
                        if (!(v->flags & 2)) { v->on = 0; v->level = 0; v->phase = ENV_OFF; break; }
                    } else v->addr += 16;
                    decode_block(v);
                }
                if (!v->on) break;
            }
        }
        if (rv_on) reverb_mix(acc, racc, n);
        for (int i = 0; i < n; i++) {
            int l = (acc[i * 2] * master_l) >> 14, r = (acc[i * 2 + 1] * master_r) >> 14;
            out[i * 2] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
            out[i * 2 + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
        }
        out += n * 2;
        frames -= n;
    }
}
