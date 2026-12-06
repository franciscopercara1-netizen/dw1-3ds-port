/* El dibujo en el otro núcleo de la 3DS: libgpu (el juego) pone los comandos de la GPU de la PS1 en una cola y un
 * hilo en el núcleo 1 se los pasa a gpulib/Unai. Así la lógica del cuadro siguiente corre mientras se dibuja el
 * anterior; el juego espera con DrawSync (port_gpu_sync) antes de mostrar la imagen.
 *
 * La cola es un anillo de palabras con un productor (el juego) y un consumidor (el hilo). Cada entrada es una
 * cabecera (tipo y cantidad) y sus palabras; una entrada nunca da la vuelta al anillo (si no entra al final, se
 * marca "volver al principio"). Las cargas de imágenes grandes se parten en trozos. */
#include <3ds.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"

void port_gpu_direct_gp0(const uint32_t *w, int n);
void port_gpu_direct_gp1(uint32_t w);
void port_gpu_direct_read(uint32_t *w, int n);
void port_gpu_init(void);
int hw_init(void);
void hw_present(int x, int y, int w, int h, int enabled);
extern int port_hw;
static volatile int hw_wanted, hw_ready;

#define RING (1u << 19)            /* palabras (2 MB) */
#define CHUNK 16384                /* la entrada más grande, en palabras */
#define T_GP0 0x10000000u
#define T_GP1 0x20000000u
#define T_WRAP 0x30000000u
#define T_PRESENT 0x40000000u          /* chip: show the PS1 picture (x, y, w, h, enabled) */

static uint32_t *ring;
static volatile uint32_t wpos, rpos;     /* en palabras; rpos lo avanza el hilo cuando terminó la entrada */
static LightEvent ev_data, ev_done;
static Thread thread;
static volatile int running;
uint32_t port_gpu_busy_ticks;           /* tiempo de dibujo (para estadísticas) */
uint32_t port_gpu_wait_ticks;           /* tiempo que el juego esperó al dibujo (para estadísticas) */

static void worker(void *arg) {
    (void)arg;
    if (hw_wanted) port_hw = hw_init();   /* citro3d lives in this thread */
    { int hw_tex_entries(void); void port_log(const char *fmt, ...); if (port_hw) port_log("chip: %d texturas en cache\n", hw_tex_entries()); }
    hw_ready = 1;
    while (running) {
        uint32_t r = rpos;
        if (r == wpos) { LightEvent_Wait(&ev_data); continue; }
        uint32_t h = ring[r], n = h & 0x0FFFFFFF;
        u64 t0 = svcGetSystemTick();
        if ((h & 0xF0000000u) == T_WRAP) r = 0;
        else {
            if ((h & 0xF0000000u) == T_GP0) port_gpu_direct_gp0(&ring[r + 1], (int)n);
            else if ((h & 0xF0000000u) == T_PRESENT) hw_present((int)ring[r + 1], (int)ring[r + 2], (int)ring[r + 3], (int)ring[r + 4], (int)ring[r + 5]);
            else port_gpu_direct_gp1(ring[r + 1]);
            r += 1 + n;
        }
        port_gpu_busy_ticks += (uint32_t)(svcGetSystemTick() - t0);
        __dmb();
        rpos = r;
        LightEvent_Signal(&ev_done);
    }
}

/* room for need words at the write position (wrapping if needed) */
static uint32_t reserve(uint32_t need) {
    for (;;) {
        uint32_t w = wpos, r = rpos;
        if (w + need + 1 > RING) {   /* not enough at the end: wrap (when the reader is not at 0) */
            if (r > need && r <= w) {
                ring[w] = T_WRAP;
                __dmb();
                wpos = 0;
                LightEvent_Signal(&ev_data);
                continue;
            }
        } else if (r <= w || w + need < r) {
            return w;
        }
        u64 t0 = svcGetSystemTick();
        LightEvent_Wait(&ev_done);   /* full: wait for the drawing to advance */
        port_gpu_wait_ticks += (uint32_t)(svcGetSystemTick() - t0);
    }
}

static void put(uint32_t type, const uint32_t *words, uint32_t n) {
    uint32_t w = reserve(n + 1);
    ring[w] = type | n;
    memcpy(&ring[w + 1], words, n * 4);
    __dmb();
    wpos = w + 1 + n;
    LightEvent_Signal(&ev_data);
}

void port_gp0_mem(const uint32_t *w, int n) {
    if (!running) { port_gpu_direct_gp0(w, n); return; }
    while (n > CHUNK) { put(T_GP0, w, CHUNK); w += CHUNK; n -= CHUNK; }
    if (n > 0) put(T_GP0, w, (uint32_t)n);
}
void port_gp1(uint32_t w) {
    if (!running) { port_gpu_direct_gp1(w); return; }
    put(T_GP1, &w, 1);
}
void port_gpu_sync(void) {
    if (!running || rpos == wpos) return;
    u64 t0 = svcGetSystemTick();
    while (rpos != wpos) LightEvent_Wait(&ev_done);
    port_gpu_wait_ticks += (uint32_t)(svcGetSystemTick() - t0);
}
void port_gpu_read(uint32_t *w, int n) {
    port_gpu_sync();
    port_gpu_direct_read(w, n);
}

/* the chip shows the picture (in order with the drawing) */
void port_gpu_present(int x, int y, int w, int h, int enabled) {
    uint32_t a[5] = { (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, (uint32_t)enabled };
    put(T_PRESENT, a, 5);
}

/* starts the drawing thread on core 1 (0 if it could not: then everything is drawn on this core).
 * use_chip: draw with the 3DS graphics chip (port_hw ends up 1 if it worked) */
int port_gpu_thread_start(int use_chip) {
    hw_wanted = use_chip;
    port_gpu_init();
    ring = malloc(RING * 4);
    if (!ring) return 0;
    LightEvent_Init(&ev_data, RESET_ONESHOT);
    LightEvent_Init(&ev_done, RESET_ONESHOT);
    APT_SetAppCpuTimeLimit(80);
    running = 1;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    thread = threadCreate(worker, NULL, 64 * 1024, prio - 1, 1, false);
    if (!thread) { running = 0; free(ring); ring = NULL; return 0; }
    while (!hw_ready) svcSleepThread(1000000);
    return 1;
}

void port_gpu_thread_stop(void) {
    if (!running) return;
    port_gpu_sync();
    running = 0;
    LightEvent_Signal(&ev_data);
    threadJoin(thread, U64_MAX);
    threadFree(thread);
}
