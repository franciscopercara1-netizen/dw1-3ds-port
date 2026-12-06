/* La lectura de películas (.STR) del disco: CdRead2 y las funciones St* de la PS1.
 *
 * Un .STR mezcla sectores de video (una imagen = varios sectores seguidos, cada uno con una cabecera de 32 bytes
 * y 2016 bytes de datos) y sectores de audio XA (ADPCM, 37800 o 18900 Hz) intercalados.
 * En la PS1 la lectora los deja en un anillo mientras gira a velocidad doble (150 sectores por segundo) y
 * StGetNext entrega la imagen siguiente cuando llegó entera. Acá StGetNext lee los sectores de la imagen siguiente
 * en el momento, pero sin adelantarse al ritmo de la lectora (espera refrescos si hace falta): así la película
 * dura lo mismo que en la consola. El audio XA que encuentra en el camino va al mezclador de sonido.
 * Con una imagen .iso (sectores de 2048 bytes) no hay audio: el video se reconoce por su cabecera. */
#include <stdint.h>
#include <string.h>
#include "port.h"

int VSync(int mode);
uint32_t port_cd_lba(void);
void snd_xa_push(const int16_t *lr, int frames, int rate);
void snd_xa_reset(void);

#define MAXSEC 24                  /* sectores de video por imagen como máximo (el anillo del juego) */
static uint8_t frame[MAXSEC * 2016];
static uint8_t hdr[32];
static int active, frame_bytes, frame_w, frame_h;
static uint32_t lba, read_count, t0;
static uint8_t raw[2352];

volatile u_long StCdIntrFlag;

void port_stream_frame_info(int *w, int *h, int *bytes) { *w = frame_w; *h = frame_h; *bytes = frame_bytes; }

/* ---- XA ADPCM: 18 grupos de 128 bytes; 4 bits: 8 unidades de 28 muestras por grupo ---- */
static int xa_old[2], xa_older[2];
static void xa_decode(const uint8_t *sub, const uint8_t *data) {
    static const int k0[4] = { 0, 60, 115, 98 }, k1[4] = { 0, 0, -52, -55 };
    static int16_t out[18 * 8 * 28];
    int coding = sub[3];
    int stereo = coding & 1, rate = (coding & 4) ? 18900 : 37800;
    if (coding & 0x10) return;     /* 8 bits: no lo usa este juego */
    int n = 0;
    for (int g = 0; g < 18; g++) {
        const uint8_t *grp = data + g * 128;
        for (int u = 0; u < 8; u++) {
            int param = grp[4 + u], shift = param & 15, f = (param >> 4) & 3;
            if (shift > 12) shift = 9;
            int ch = stereo ? (u & 1) : 0;
            int16_t *o;
            int step;
            if (stereo) { o = out + n + (u >> 1) * 28 * 2 + ch; step = 2; }
            else { o = out + n + u * 28; step = 1; }
            for (int j = 0; j < 28; j++) {
                int nib = (grp[16 + j * 4 + (u >> 1)] >> ((u & 1) * 4)) & 15;
                int s = ((int16_t)(nib << 12)) >> shift;
                s += (xa_old[ch] * k0[f] + xa_older[ch] * k1[f] + 32) >> 6;
                if (s > 32767) s = 32767;
                if (s < -32768) s = -32768;
                xa_older[ch] = xa_old[ch];
                xa_old[ch] = s;
                o[j * step] = (int16_t)s;
            }
        }
        n += 8 * 28;
    }
    if (stereo) snd_xa_push(out, n / 2, rate);
    else {   /* mono: each sample to both sides */
        static int16_t lr[18 * 8 * 28 * 2];
        for (int i = 0; i < n; i++) lr[i * 2] = lr[i * 2 + 1] = out[i];
        snd_xa_push(lr, n, rate);
    }
}

/* the drive's pace: 150 sectors per second from the start of the read (plus what fits in the ring) */
static void wait_for_drive(void) {
    for (int guard = 0; guard < 600; guard++) {
        uint32_t arrived = (port_vsync_count - t0) * 150u / 60u + MAXSEC;
        if (read_count < arrived) return;
        VSync(0);
    }
}

int CdRead2(long mode) {
    (void)mode;
    lba = port_cd_lba();
    read_count = 0;
    t0 = port_vsync_count;
    active = 1;
    xa_old[0] = xa_old[1] = xa_older[0] = xa_older[1] = 0;
    snd_xa_reset();
    return 1;
}

void StSetRing(u_long *ring, u_long size) { (void)ring; (void)size; }
void StSetStream(u_long mode, u_long start, u_long end, void (*f1)(void), void (*f2)(void)) {
    (void)mode; (void)start; (void)end; (void)f1; (void)f2;
}
void StUnSetRing(void) { active = 0; snd_xa_reset(); }
u_long StFreeRing(u_long *base) { (void)base; return 0; }
int StGetBackloc(void *loc) { (void)loc; return 0; }
void StCdInterrupt(void) {}

/* the next whole picture: 0 and its data and header, or 1 if there is none */
u_long StGetNext(u_long **addr, u_long **header) {
    if (!active) return 1;
    int have = 0, nsec = 0;
    for (int tries = 0; tries < 400; tries++) {
        wait_for_drive();
        const uint8_t *ud;
        const uint8_t *sub = NULL;
        if (port_disc_read_raw(lba, raw)) { sub = raw + 16; ud = raw + 24; }
        else if (port_disc_read(lba, 1, raw)) ud = raw;
        else { active = 0; return 1; }
        lba++;
        read_count++;
        if (sub && (sub[2] & 0x04) && (sub[2] & 0x20)) { xa_decode(sub, ud); continue; }   /* audio (Form 2) */
        if (ud[0] != 0x60 || ud[1] != 0x01) continue;                                     /* not video */
        int idx = ud[4] | ud[5] << 8, cnt = ud[6] | ud[7] << 8;
        if (cnt <= 0 || cnt > MAXSEC || idx >= cnt) continue;
        if (idx == 0) { have = 0; nsec = cnt; memcpy(hdr, ud, 32); }
        if (idx != have || cnt != nsec) { have = 0; continue; }   /* a missing sector: wait for the next picture */
        memcpy(frame + idx * 2016, ud + 32, 2016);
        if (++have == nsec) {
            frame_bytes = nsec * 2016;
            frame_w = hdr[16] | hdr[17] << 8;
            frame_h = hdr[18] | hdr[19] << 8;
            *addr = (u_long *)frame;
            *header = (u_long *)hdr;
            return 0;
        }
    }
    return 1;
}
