/* La salida de sonido en la 3DS: un hilo en el núcleo 1 llena búferes de audio (snd_render: el chip de sonido de
 * la PS1 en software, 44100 Hz estéreo) y se los da al procesador de sonido de la 3DS (DSP, con ndsp).
 * Cuando el DSP termina un búfer avisa (ndspSetCallback) y el hilo lo vuelve a llenar; mientras tanto duerme.
 * Si el DSP no arranca (falta sdmc:/3ds/dspfirm.cdc en una consola real), ese archivo se saca de la propia consola
 * (rt/dspdump3ds.c) y se prueba otra vez; si tampoco, el juego sigue sin sonido. */
#include <3ds.h>
#include <string.h>
#include "port.h"

void snd_render(int16_t *out, int frames);

#define NBUF 4
#define FRAMES 1024                 /* por búfer: 23 ms */

static ndspWaveBuf wave[NBUF];
static int16_t *pcm;
static LightEvent ev_free;
static LightLock lock;
static Thread thread;
static volatile int running;

int port_audio_running(void) { return running; }
void port_audio_lock(void) { if (running) LightLock_Lock(&lock); }
void port_audio_unlock(void) { if (running) LightLock_Unlock(&lock); }

static void on_done(void *arg) { (void)arg; LightEvent_Signal(&ev_free); }

static void worker(void *arg) {
    (void)arg;
    while (running) {
        for (int i = 0; i < NBUF; i++) {
            if (wave[i].status != NDSP_WBUF_DONE && wave[i].status != NDSP_WBUF_FREE) continue;
            snd_render(wave[i].data_pcm16, FRAMES);
            DSP_FlushDataCache(wave[i].data_pcm16, FRAMES * 4);
            ndspChnWaveBufAdd(0, &wave[i]);
        }
        LightEvent_Wait(&ev_free);
    }
}

int port_dspfirm_ensure(void);   /* rt/dspdump3ds.c */
int port_audio_start(void) {
    if (R_FAILED(ndspInit())) {   /* (no sdmc:/3ds/dspfirm.cdc: it is taken from the console itself, and again) */
        if (!port_dspfirm_ensure() || R_FAILED(ndspInit())) return 0;
    }
    pcm = linearAlloc(NBUF * FRAMES * 4);
    if (!pcm) { ndspExit(); return 0; }
    memset(pcm, 0, NBUF * FRAMES * 4);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, 44100.0f);
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = { 1.0f, 1.0f };
    ndspChnSetMix(0, mix);
    memset(wave, 0, sizeof wave);
    for (int i = 0; i < NBUF; i++) {
        wave[i].data_pcm16 = pcm + i * FRAMES * 2;
        wave[i].nsamples = FRAMES;
        wave[i].status = NDSP_WBUF_FREE;
    }
    LightLock_Init(&lock);
    LightEvent_Init(&ev_free, RESET_ONESHOT);
    ndspSetCallback(on_done, NULL);
    running = 1;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    thread = threadCreate(worker, NULL, 32 * 1024, prio - 2, 1, false);   /* núcleo 1, antes que el dibujo */
    if (!thread) thread = threadCreate(worker, NULL, 32 * 1024, prio - 2, 0, false);
    if (!thread) { running = 0; ndspExit(); return 0; }
    return 1;
}

void port_audio_stop(void) {
    if (!running) return;
    running = 0;
    LightEvent_Signal(&ev_free);
    threadJoin(thread, U64_MAX);
    threadFree(thread);
    ndspExit();
}
