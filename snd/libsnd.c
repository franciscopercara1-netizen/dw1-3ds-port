/* libsnd / libspu: el sonido de la PS1 que usa el juego, sobre el chip de sonido en software (snd/spu.c).
 *
 *  - Bancos de sonido (VAB): SsVabOpenHeadSticky lee la cabecera (programas = instrumentos, tonos = muestras con su
 *    nota central, rango de notas, volumen, paneo y envolvente), SsVabTransBody copia las muestras a la memoria del
 *    chip en la dirección que eligió el juego.
 *  - Efectos: SsUtKeyOnV toca un tono en una voz elegida (el juego usa las voces 10 a 23).
 *  - Música: SsSeqOpen/SsSeqPlay tocan una secuencia SEQ (como un MIDI: notas, instrumentos, volumen, paneo, curva
 *    de tono, tempo y lazos). La música usa las voces 0 a 9. La secuencia avanza dentro de snd_render, al ritmo del
 *    audio que se mezcla, en el hilo de sonido.
 *
 * snd_render(salida, cuadros) mezcla audio estéreo a 44100 Hz; lo llama la salida de audio del sistema.
 * Las funciones del juego y snd_render se turnan con port_audio_lock/unlock. */
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "spu.h"

void port_audio_lock(void);
void port_audio_unlock(void);

#define NVABS 16
#define SEQ_VOICES 10            /* voices 0..9 are the music's */

typedef struct {
    uint8_t tones, mvol, prior, mode, mpan, r0; int16_t attr; uint32_t r1, r2;
} ProgAtr;
typedef struct {
    uint8_t prior, mode, vol, pan, center, shift, min, max, vibW, vibT, porW, porT, pbmin, pbmax, r1, r2;
    uint16_t adsr1, adsr2; int16_t prog, vag, reserved[4];
} VagAtr;

typedef struct {
    int open;
    uint8_t mvol, pan;
    int ps;
    const ProgAtr *progs;
    const VagAtr *tones;           /* ps * 16 */
    uint32_t vag_addr[256];        /* spu_ram address of each VAG (1-based numbers) */
    uint32_t sbaddr, body_size;
} Vab;
static Vab vabs[NVABS];
static int master_vol = 127;

/* ---- banks ---- */
short SsVabOpenHeadSticky(unsigned char *addr, short vabid, unsigned long sbaddr) {
    if (vabid < 0 || vabid >= NVABS || !addr || memcmp(addr, "pBAV", 4)) return -1;
    port_audio_lock();
    Vab *b = &vabs[vabid];
    memset(b, 0, sizeof *b);
    const uint8_t *h = addr;
    b->ps = h[18] | h[19] << 8;
    b->mvol = h[24];
    b->pan = h[25];
    b->progs = (const ProgAtr *)(h + 32);
    b->tones = (const VagAtr *)(h + 32 + 128 * 16);
    const uint16_t *sizes = (const uint16_t *)(h + 32 + 128 * 16 + b->ps * 16 * 32);
    b->sbaddr = (uint32_t)sbaddr;
    uint32_t a = (uint32_t)sbaddr;
    for (int i = 0; i < 256; i++) {
        a += (uint32_t)sizes[i] << 3;
        if (i < 255) b->vag_addr[i + 1] = a;
    }
    b->vag_addr[0] = (uint32_t)sbaddr;   /* VAG n (from 1) starts after the sizes 0..n-1 */
    b->body_size = a - (uint32_t)sbaddr;
    b->open = 1;
    port_audio_unlock();
    return vabid;
}
short SsVabTransBody(unsigned char *addr, short vabid) {
    if (vabid < 0 || vabid >= NVABS || !vabs[vabid].open) return -1;
    Vab *b = &vabs[vabid];
    uint32_t n = b->body_size;
    if (b->sbaddr >= SPU_RAM_SIZE) return -1;
    if (b->sbaddr + n > SPU_RAM_SIZE) n = SPU_RAM_SIZE - b->sbaddr;
    port_audio_lock();
    memcpy(&spu_ram[b->sbaddr], addr, n);
    port_audio_unlock();
    return vabid;
}
short SsVabTransCompleted(short f) { (void)f; return 1; }
void SsVabClose(short vabid) {
    if (vabid < 0 || vabid >= NVABS) return;
    port_audio_lock();
    for (int v = 0; v < SPU_VOICES; v++)   /* voices still playing this bank stop */
        if (spu_voices[v].on && spu_voices[v].vab == vabid) { spu_voices[v].on = 0; spu_voices[v].keyed = 0; }
    vabs[vabid].open = 0;
    port_audio_unlock();
}
unsigned long SsUtGetVBaddrInSB(short vabid) { return vabid >= 0 && vabid < NVABS ? vabs[vabid].sbaddr : 0; }

/* ---- playing one tone in one voice ---- */
static uint32_t pitch_of(const VagAtr *t, int note, int fine, int bend) {
    /* semitones from the tone's center note; fine and the tone's shift in 1/128 semitone; bend in semitones/8192 */
    double semis = (note - t->center) + (fine + t->shift) / 128.0 + bend / 8192.0;   /* shift raises (as the PS1) */
    double p = 4096.0 * pow(2.0, semis / 12.0);
    if (p > 0x3FFF) p = 0x3FFF;
    return (uint32_t)p;
}
/* volume 0..127 and pan 0..127 (64 = center) -> the voice's left/right */
static void set_vol(SpuVoice *v, int vol, int pan) {
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (pan < 0) pan = 0;
    if (pan > 127) pan = 127;
    int l = pan <= 64 ? 127 : 127 - (pan - 64) * 2, r = pan >= 64 ? 127 : pan * 2;
    v->vol_l = vol * l * 0x4000 / (127 * 127);
    v->vol_r = vol * r * 0x4000 / (127 * 127);
}
static int start_tone(int voice, int vab, int prog, int tone, int note, int fine, int vol, int pan, int bend) {
    if (vab < 0 || vab >= NVABS || !vabs[vab].open || prog < 0 || prog >= vabs[vab].ps || tone < 0 || tone > 15) return 0;
    Vab *b = &vabs[vab];
    const VagAtr *t = &b->tones[prog * 16 + tone];
    if (t->vag <= 0 || t->vag > 255) return 0;
    SpuVoice *v = &spu_voices[voice];
    v->start = b->vag_addr[t->vag];
    v->adsr1 = t->adsr1;
    v->adsr2 = t->adsr2;
    v->pitch = pitch_of(t, note, fine, bend);
    v->vab = vab; v->prog = prog; v->tone = tone; v->note = note;
    v->reverb = (t->mode & 4) != 0;
    int tv = vol * t->vol / 127 * b->progs[prog].mvol / 127 * b->mvol / 127;
    set_vol(v, tv, pan + (t->pan - 64) + (b->progs[prog].mpan - 64));
    spu_key_on(voice);
    return 1;
}

short SsUtKeyOnV(short voice, short vabId, short prog, short tone, short note, short fine, short voll, short volr) {
    if (voice < 0 || voice >= SPU_VOICES) return -1;
    port_audio_lock();
    int vol = voll > volr ? voll : volr;
    int pan = vol ? 64 + (volr - voll) * 64 / (vol ? vol : 1) : 64;
    spu_voices[voice].seq = -1;
    int ok = start_tone(voice, vabId, prog, tone, note, fine, vol, pan, 0);
    port_audio_unlock();
    return ok ? voice : -1;
}
short SsUtKeyOffV(short voice) {
    if (voice < 0 || voice >= SPU_VOICES) return -1;
    port_audio_lock();
    spu_key_off(voice);
    port_audio_unlock();
    return 0;
}
void SsUtAllKeyOff(short mode) {
    (void)mode;
    port_audio_lock();
    for (int v = 0; v < SPU_VOICES; v++) spu_key_off(v);
    port_audio_unlock();
}
short SsUtAutoVol(short vc, short start, short end, short time) { (void)vc; (void)start; (void)end; (void)time; return 0; }
long SpuGetKeyStatus(unsigned long voice) {
    for (int v = 0; v < SPU_VOICES; v++) if (voice & (1u << v)) return spu_status(v);
    return 0;
}

/* ---- music (SEQ) ---- */
typedef struct {
    const uint8_t *data, *start, *pos, *loop;
    int open, playing, vab, loops_left, loop_count, infinite;
    uint8_t status;
    uint32_t tempo, res;            /* microseconds per quarter, ticks per quarter */
    uint64_t wait;                  /* ticks until the next event, 32.32 */
    int vol_l, vol_r;
    uint8_t prog[16], cvol[16], cpan[16];
    int bend[16];
} Seq;
static Seq seqs[2];

static uint32_t varlen(const uint8_t **p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) { uint8_t c = *(*p)++; v = v << 7 | (c & 0x7F); if (!(c & 0x80)) break; }
    return v;
}
static void seq_note_off(int s, int ch, int note) {
    for (int v = 0; v < SEQ_VOICES; v++)
        if (spu_voices[v].seq == s && spu_voices[v].chan == ch && spu_voices[v].note == note && spu_voices[v].keyed) spu_key_off(v);
}
static int seq_voice(void) {
    int best = -1;
    for (int v = 0; v < SEQ_VOICES; v++) if (!spu_voices[v].on) return v;
    for (int v = 0; v < SEQ_VOICES; v++)   /* all busy: the oldest released one, else the oldest */
        if (best < 0 || (!spu_voices[v].keyed && spu_voices[best].keyed) ||
            (spu_voices[v].keyed == spu_voices[best].keyed && spu_voices[v].age > spu_voices[best].age)) best = v;
    return best;
}
static void seq_note_on(int s, int ch, int note, int vel) {
    Seq *q = &seqs[s];
    Vab *b = &vabs[q->vab];
    int prog = q->prog[ch];
    if (!b->open || prog >= b->ps) return;
    int n = b->progs[prog].tones;
    for (int t = 0; t < 16 && n > 0; t++) {
        const VagAtr *a = &b->tones[prog * 16 + t];
        if (a->vag <= 0) continue;
        n--;
        if (note < a->min || note > a->max) continue;
        int v = seq_voice();
        spu_voices[v].seq = s;
        spu_voices[v].chan = ch;
        int bend = q->bend[ch] * (q->bend[ch] >= 0 ? a->pbmax : a->pbmin);
        int vol = vel * q->cvol[ch] / 127;
        start_tone(v, q->vab, prog, t, note, 0, vol, q->cpan[ch], bend);
        /* the music's volume curve, measured against the PS1 (key on registers in a reference emulator): the
         * register is the linear volume squared, times the sequence volume (SsSeqSetVol) to the fourth */
        SpuVoice *sv = &spu_voices[v];
        double sl = q->vol_l / 127.0, sr = q->vol_r / 127.0, mv = master_vol / 127.0;
        sv->vol_l = (int)((double)sv->vol_l * sv->vol_l / 0x4000 * sl * sl * sl * sl * mv);
        sv->vol_r = (int)((double)sv->vol_r * sv->vol_r / 0x4000 * sr * sr * sr * sr * mv);
    }
}
static void seq_rewind(Seq *q) {
    q->pos = q->start;
    q->status = 0;
    q->wait = (uint64_t)varlen(&q->pos) << 32;
}
static void seq_stop_voices(int s) {
    for (int v = 0; v < SEQ_VOICES; v++) if (spu_voices[v].seq == s && spu_voices[v].on) spu_key_off(v);
}
/* runs the events that are due */
static void seq_events(int s) {
    Seq *q = &seqs[s];
    while (q->playing && q->wait < (1ull << 32)) {
        uint8_t c = *q->pos;
        if (c & 0x80) { q->status = c; q->pos++; }
        uint8_t st = q->status, ch = st & 15;
        switch (st >> 4) {
        case 0x8: seq_note_off(s, ch, q->pos[0]); q->pos += 2; break;
        case 0x9:
            if (q->pos[1]) seq_note_on(s, ch, q->pos[0], q->pos[1]); else seq_note_off(s, ch, q->pos[0]);
            q->pos += 2;
            break;
        case 0xA: q->pos += 2; break;
        case 0xB: {
            uint8_t cc = q->pos[0], val = q->pos[1];
            q->pos += 2;
            if (cc == 7) q->cvol[ch] = val;
            else if (cc == 10) q->cpan[ch] = val;
            else if (cc == 99 && val == 20) { q->loop = q->pos; q->loop_count = -1; }   /* loop start */
            else if (cc == 6 && q->loop_count == -1) { q->loop_count = val; q->loops_left = val; }
            else if (cc == 99 && val == 30 && q->loop) {                                 /* loop end */
                if (q->loop_count == 0 || q->loop_count == 127 || q->loop_count == -1 || --q->loops_left > 0) q->pos = q->loop;
            }
            break;
        }
        case 0xC: q->prog[ch] = q->pos[0]; q->pos += 1; break;
        case 0xD: q->pos += 1; break;
        case 0xE: {
            q->bend[ch] = ((q->pos[1] << 7) | q->pos[0]) - 0x2000;
            q->pos += 2;
            for (int v = 0; v < SEQ_VOICES; v++) {
                SpuVoice *sv = &spu_voices[v];
                if (sv->seq != s || sv->chan != ch || !sv->on) continue;
                const VagAtr *a = &vabs[sv->vab].tones[sv->prog * 16 + sv->tone];
                sv->pitch = pitch_of(a, sv->note, 0, q->bend[ch] * (q->bend[ch] >= 0 ? a->pbmax : a->pbmin));
            }
            break;
        }
        case 0xF:
            if (st == 0xFF) {
                /* Sony's SEQ meta events have no length byte (unlike MIDI): FF 51 tt tt tt (tempo), FF 2F (end) */
                uint8_t type = q->pos[0];
                q->pos++;
                if (type == 0x51) { q->tempo = (uint32_t)q->pos[0] << 16 | q->pos[1] << 8 | q->pos[2]; q->pos += 3; }
                else if (type != 0x2F) { q->playing = 0; seq_stop_voices(s); return; }
                if (type == 0x2F) {   /* end of the track: again, or stop */
                    if (q->infinite || --q->loops_left > 0) { seq_rewind(q); continue; }
                    q->playing = 0;
                    seq_stop_voices(s);
                    return;
                }
                q->status = 0;
            } else { q->playing = 0; return; }
            break;
        default: q->playing = 0; return;   /* not a valid event: stop */
        }
        q->wait += (uint64_t)varlen(&q->pos) << 32;
    }
}

short SsSeqOpen(unsigned long *addr, short vabid) {
    const uint8_t *d = (const uint8_t *)addr;
    if (!d || memcmp(d, "pQES", 4)) return -1;
    port_audio_lock();
    Seq *q = &seqs[0];
    memset(q, 0, sizeof *q);
    q->data = d;
    q->res = (uint32_t)(d[8] << 8 | d[9]);
    q->tempo = (uint32_t)d[10] << 16 | d[11] << 8 | d[12];
    if (!q->res) q->res = 480;
    if (!q->tempo) q->tempo = 500000;
    q->start = d + 15;
    q->vab = vabid;
    q->vol_l = q->vol_r = 127;
    for (int i = 0; i < 16; i++) { q->cvol[i] = 127; q->cpan[i] = 64; }
    q->open = 1;
    port_audio_unlock();
    return 0;
}
void SsSeqPlay(short seq, char mode, short l_count) {
    if (seq != 0 || !seqs[0].open) return;
    (void)mode;
    port_audio_lock();
    Seq *q = &seqs[0];
    seq_rewind(q);
    q->infinite = l_count == 0;
    q->loops_left = l_count;
    q->playing = 1;
    port_audio_unlock();
}
void SsSeqStop(short seq) {
    if (seq != 0) return;
    port_audio_lock();
    seqs[0].playing = 0;
    seq_stop_voices(0);
    port_audio_unlock();
}
void SsSeqClose(short seq) { if (seq == 0) { SsSeqStop(0); seqs[0].open = 0; } }
void SsSeqSetVol(short seq, short l, short r) { if (seq == 0) { seqs[0].vol_l = l; seqs[0].vol_r = r; } }

void SsInit(void) {}
void SsSetTableSize(char *table, short s_max, short t_max) { (void)table; (void)s_max; (void)t_max; }
void SsSetTickMode(long mode) { (void)mode; }
void SsStart(void) {}
void SsEnd(void) {}
void SsQuit(void) {}
void SsSetMVol(short l, short r) { master_vol = l > r ? l : r; }

/* reverb: only "Studio Medium" (the one this game asks for); see spu_reverb */
typedef struct { uint32_t mask; int32_t mode; int16_t depth_l, depth_r; int32_t delay, feedback; } RevAttr;
static int rev_mode = -1, rev_on, rev_dl, rev_dr;
static void rev_apply(void) { port_audio_lock(); spu_reverb(rev_on && rev_mode == 3, rev_dl, rev_dr); port_audio_unlock(); }
void SpuClearReverbWorkArea(long mode) { (void)mode; }
long SpuSetReverb(long on) { rev_on = on != 0; rev_apply(); return on; }
void SpuSetReverbDepth(void *attr) {
    const RevAttr *a = attr;
    if (a->mask & 2) rev_dl = a->depth_l;
    if (a->mask & 4) rev_dr = a->depth_r;
    rev_apply();
}
long SpuSetReverbModeParam(void *attr) {
    const RevAttr *a = attr;
    if (a->mask & 1) rev_mode = a->mode & 0xFF;
    if (a->mask & 2) rev_dl = a->depth_l;
    if (a->mask & 4) rev_dr = a->depth_r;
    rev_apply();
    return 0;
}
unsigned long SpuSetReverbVoice(long on, unsigned long voice) { (void)on; return voice; }

/* ---- the CD's audio (XA, from the movies: shim/psyq/stream.c): a ring at its own rate, mixed in resampled ---- */
#define XA_RING 32768u   /* stereo frames (0.87 s at 37800 Hz) */
static int16_t xa_ring[XA_RING * 2];
static volatile uint32_t xa_w, xa_r;
static uint32_t xa_frac, xa_step;
static int16_t xa_prev[2];
void snd_xa_push(const int16_t *lr, int frames, int rate) {
    port_audio_lock();
    xa_step = (uint32_t)(((uint64_t)rate << 16) / SPU_RATE);
    for (int i = 0; i < frames && xa_w - xa_r < XA_RING; i++) {
        uint32_t k = (xa_w % XA_RING) * 2;
        xa_ring[k] = lr[i * 2]; xa_ring[k + 1] = lr[i * 2 + 1];
        xa_w++;
    }
    port_audio_unlock();
}
void snd_xa_reset(void) {
    port_audio_lock();
    xa_w = xa_r = 0; xa_frac = 0; xa_prev[0] = xa_prev[1] = 0;
    port_audio_unlock();
}
static void xa_mix(int16_t *out, int n) {   /* (with the lock held) */
    for (int i = 0; i < n && xa_r != xa_w; i++) {
        uint32_t k = (xa_r % XA_RING) * 2;
        for (int c = 0; c < 2; c++) {
            int cur = xa_ring[k + c];
            int s = xa_prev[c] + (((cur - xa_prev[c]) * (int)(xa_frac >> 4)) >> 12) + out[i * 2 + c];
            out[i * 2 + c] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        xa_frac += xa_step;
        while (xa_frac >= 0x10000 && xa_r != xa_w) {
            xa_frac -= 0x10000;
            xa_prev[0] = xa_ring[k]; xa_prev[1] = xa_ring[k + 1];
            xa_r++;
            k = (xa_r % XA_RING) * 2;
        }
    }
}

/* ---- the output: frames of stereo 44100 Hz audio (the music advances with them) ---- */
void snd_render(int16_t *out, int frames) {
    while (frames > 0) {   /* in pieces of 64, so the game never waits long for the lock */
        int n = frames > 64 ? 64 : frames;
        port_audio_lock();
        Seq *q = &seqs[0];
        if (q->playing) {
            seq_events(0);
            /* ticks in n samples = n * res * 1e6 / tempo / 44100 */
            /* (per sample first: n * res * 1e6 << 32 does not fit in 64 bits; that made the music crawl) */
            uint64_t per_sample = ((uint64_t)q->res * 1000000ull << 32) / ((uint64_t)q->tempo * SPU_RATE);
            uint64_t ticks = per_sample * (uint64_t)n;
            q->wait = q->wait > ticks ? q->wait - ticks : 0;
        }
        spu_mix(out, n, 0x4000, 0x4000);
        if (xa_r != xa_w) xa_mix(out, n);
        port_audio_unlock();
        out += n * 2;
        frames -= n;
    }
}
