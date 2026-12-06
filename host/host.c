/* El arnés de prueba en la PC: el mismo juego, sin ventana, en Linux (x86 de 32 bits).
 *
 *   dw1_host DISCO CUADROS CAPTURA_CADA "boton@cuadro,boton@cuadro..."
 *
 * Corre CUADROS refrescos (60 por segundo de juego), guarda una captura de la pantalla de la PS1 cada CAPTURA_CADA
 * refrescos (capturas/NNNNNN.ppm) y aprieta los botones pedidos (cada pulsación dura 6 refrescos). Botones:
 * start select x o cuadrado triangulo arriba abajo izq der l1 r1 l2 r2.
 *
 * El juego guarda direcciones de 24 bits en sus listas de dibujo (como la PS1): todo lo suyo tiene que estar por
 * debajo de 16 MB. Por eso el programa se enlaza en 0x400000 y el juego corre en un hilo cuya pila es un arreglo
 * del programa (las pilas normales de Linux están muy arriba). */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include "port.h"

int game_main(void);

static FILE *disc;
static int disc_raw;           /* imagen .bin de 2352 bytes por sector (si no, .iso de 2048) */
static uint32_t disc_secs;
volatile uint32_t port_vsync_count;
static uint32_t max_frames = 600, cap_every = 60;

typedef struct { uint32_t mask; uint32_t frame; } Press;
static Press presses[8192];
static int n_presses;

void port_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void port_exit(int code) { fprintf(stderr, "port_exit(%d) en el cuadro %u\n", code, port_vsync_count); fflush(NULL); _exit(code); }
const char *port_save_dir(void) { return "host_partidas"; }

int port_disc_read(uint32_t lba, uint32_t count, void *buf) {
    uint8_t *o = buf;
    for (uint32_t i = 0; i < count; i++) {
        if (lba + i >= disc_secs) return 0;
        if (disc_raw) {
            fseek(disc, (long)(lba + i) * 2352 + 24, SEEK_SET);
        } else fseek(disc, (long)(lba + i) * 2048, SEEK_SET);
        if (fread(o + i * 2048, 1, 2048, disc) != 2048) return 0;
    }
    return 1;
}
uint32_t port_disc_sectors(void) { return disc_secs; }
int port_disc_read_raw(uint32_t lba, void *buf) {
    if (!disc_raw || lba >= disc_secs) return 0;
    fseek(disc, (long)lba * 2352, SEEK_SET);
    return fread(buf, 1, 2352, disc) == 2352;
}

static const struct { const char *name; uint32_t mask; } buttons[] = {
    { "select", 1 << 8 }, { "start", 1 << 11 }, { "arriba", 1 << 12 }, { "der", 1 << 13 }, { "abajo", 1 << 14 },
    { "izq", 1 << 15 }, { "l2", 1 << 0 }, { "r2", 1 << 1 }, { "l1", 1 << 2 }, { "r1", 1 << 3 },
    { "triangulo", 1 << 4 }, { "o", 1 << 5 }, { "x", 1 << 6 }, { "cuadrado", 1 << 7 },
};
uint16_t port_pad2_buttons(void) {
    uint32_t m = 0;
    for (int i = 0; i < n_presses; i++)
        if (port_vsync_count >= presses[i].frame && port_vsync_count < presses[i].frame + 6) m |= presses[i].mask;
    return (uint16_t)(m >> 16);
}
uint16_t port_pad_buttons(void) {
    uint32_t m = 0;
    for (int i = 0; i < n_presses; i++)
        if (port_vsync_count >= presses[i].frame && port_vsync_count < presses[i].frame + 6) m |= presses[i].mask;
    return (uint16_t)m;
}

int panel_render(uint16_t *buf);
void panel_touch(int x, int y);
int panel_tab_count(void);
void panel_set_tab(int t);
int panel_get_tab(void);
static void save_panel(const uint16_t *buf, const char *name) {
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fprintf(f, "P6\n320 240\n255\n");
    for (int i = 0; i < 320 * 240; i++) {
        uint16_t c = buf[i];
        uint8_t px[3] = { (uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3) };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}
/* PANEL=1: the bottom-screen panel (every tab outside battle) next to each capture: capturas/NNNNNN_panelT.ppm */
static void capture_panel(void) {
  static uint16_t buf[320 * 240];
  char name[64];
  extern int8_t GAME_STATE;
  if (getenv("PANELBENCH")) {   /* how long the panel takes to draw (the screen it is on), 300 times */
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 300; i++) { port_vsync_count += 10; panel_render(buf); }
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("PANELBENCH estado %d: %.3f ms por dibujo\n", GAME_STATE, ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / 300);
  }
  if (GAME_STATE == 1) {
    panel_render(buf);
    snprintf(name, sizeof name, "capturas/%06u_panel.ppm", port_vsync_count);
    save_panel(buf, name);
    return;
  }
  int keep = panel_get_tab();
  if (getenv("PANELONE")) {   /* only the screen it is on (to test the buttons' frame) */
    panel_render(buf);
    snprintf(name, sizeof name, "capturas/%06u_panel.ppm", port_vsync_count);
    save_panel(buf, name);
    return;
  }
  for (int t = 0; t < panel_tab_count(); t++) {
    panel_set_tab(t);
    panel_render(buf);
    snprintf(name, sizeof name, "capturas/%06u_panel%d.ppm", port_vsync_count, t);
    save_panel(buf, name);
  }
  panel_set_tab(keep);
  panel_render(buf);   /* the screen it is on, last (the buttons' frame goes by what was drawn) */
}
/* TOQUES=cuadro:x:y,...: touches on the panel (as the 3DS's bottom screen) */
static void touches(void) {
  static char *list; static int init;
  if (!init) { init = 1; const char *e = getenv("TOQUES"); if (e) list = strdup(e); }
  if (!list) return;
  for (char *p = list; *p; ) {
    unsigned f; int x, y, n = 0;
    if (sscanf(p, "%u:%d:%d%n", &f, &x, &y, &n) < 3) break;
    if (f == port_vsync_count) panel_touch(x, y);
    p += n;
    if (*p == ',') p++;
  }
}
static void capture(void) {
    if (getenv("PANEL")) capture_panel();
    int x, y, w, h, rgb24, en;
    port_gpu_display(&x, &y, &w, &h, &rgb24, &en);
    const uint16_t *v = port_gpu_vram();
    char name[64];
    snprintf(name, sizeof name, "capturas/%06u.ppm", port_vsync_count);
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint8_t px[3] = { 0, 0, 0 };
            if (en) {
                if (rgb24) {
                    const uint8_t *b = (const uint8_t *)&v[((y + j) & 511) * 1024];
                    int o = (x * 2 + i * 3) & 2047;
                    px[0] = b[o]; px[1] = b[(o + 1) & 2047]; px[2] = b[(o + 2) & 2047];
                } else {
                    uint16_t c = v[((y + j) & 511) * 1024 + ((x + i) & 1023)];
                    px[0] = (uint8_t)((c & 31) << 3); px[1] = (uint8_t)((c >> 5 & 31) << 3); px[2] = (uint8_t)((c >> 10 & 31) << 3);
                }
            }
            fwrite(px, 1, 3, f);
        }
    fclose(f);
}

/* sound: the PC has no output; WAV=archivo.wav saves what it would play (44100 Hz stereo) */
void port_audio_lock(void) {}
void port_audio_unlock(void) {}
void snd_render(int16_t *out, int frames);
static FILE *wav;
static uint32_t wav_bytes;
static void wav_header(void) {
    uint8_t h[44] = "RIFF....WAVEfmt \x10\0\0\0\1\0\2\0\x44\xac\0\0\x10\xb1\x02\0\4\0\x10\0data....";
    uint32_t a = wav_bytes + 36;
    memcpy(h + 4, &a, 4);
    memcpy(h + 40, &wav_bytes, 4);
    fseek(wav, 0, SEEK_SET);
    fwrite(h, 1, 44, wav);
    fseek(wav, 0, SEEK_END);
}
static void sound_frame(void) {
    static int16_t buf[2 * 800];
    static uint32_t made;
    uint32_t want = (uint32_t)((uint64_t)port_vsync_count * 44100 / 60) - made;   /* 735 per refresh */
    snd_render(buf, (int)want);
    made += want;
    if (wav) { fwrite(buf, 4, want, wav); wav_bytes += want * 4; }
}

/* the presses script: "boton@cuadro,..." */
static void parse_presses(const char *script) {
    char *s = strdup(script), *tok, *save = NULL;
    n_presses = 0;
    for (tok = strtok_r(s, ",", &save); tok && n_presses < 8192; tok = strtok_r(NULL, ",", &save)) {
        char *at = strchr(tok, '@');
        if (!at) continue;
        *at = 0;
        int pad2 = 0;   /* "o2": el mando 2 */
        size_t tl = strlen(tok);
        if (tl > 1 && tok[tl - 1] == '2' && strcmp(tok, "l2") && strcmp(tok, "r2")) { pad2 = 1; tok[tl - 1] = 0; }
        else if (tl > 2 && tok[tl - 1] == '2' && (tok[tl - 2] == '2')) { pad2 = 1; tok[tl - 1] = 0; }
        for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; i++)
            if (!strcmp(tok, buttons[i].name)) { presses[n_presses].mask = buttons[i].mask << (pad2 * 16); presses[n_presses++].frame = (uint32_t)atoi(at + 1); }
    }
    free(s);
}

/* CHECKPOINT=cuadro CPFIFO=archivo: al llegar a ese cuadro el arnés se queda esperando órdenes en el FIFO, una por
 * línea: "CUADROS CADA BOTONES CARPETA". Cada orden sigue el juego desde ese punto en un proceso hijo (fork), con
 * sus capturas en CARPETA/capturas: así se prueba muchas veces desde el mismo lugar sin volver a jugar el comienzo. */
static void checkpoint_server(void) {
    signal(SIGCHLD, SIG_IGN);
    fprintf(stderr, "punto de control en el cuadro %u: esperando órdenes\n", port_vsync_count);
    for (;;) {
        FILE *f = fopen(getenv("CPFIFO"), "r");
        if (!f) { sleep(1); continue; }
        char line[4096];
        while (fgets(line, sizeof line, f)) {
            unsigned maxf = 0, every = 0;
            char presses_s[3800] = "", dir[256] = "";
            if (sscanf(line, "%u %u %3799s %255s", &maxf, &every, presses_s, dir) < 4) continue;
            fflush(NULL);
            if (fork() == 0) {
                fclose(f);
                if (chdir(dir) == 0) mkdir("capturas", 0777);
                max_frames = maxf; cap_every = every;
                parse_presses(strcmp(presses_s, "-") ? presses_s : "");
                return;
            }
        }
        fclose(f);
    }
}

void port_run_vsync_callback(void);
void port_vsync(void) {
    port_vsync_count++;
    static long cp_at = -2;
    if (cp_at == -2) { const char *e = getenv("CHECKPOINT"); cp_at = e ? atol(e) : -1; }
    if ((long)port_vsync_count == cp_at) checkpoint_server();
    sound_frame();
    port_run_vsync_callback();
    { extern void test_battle_tick(void); extern int port_test_force_battle;
      static long force_at = -2;
      if (force_at == -2) { const char *e = getenv("BATALLA"); force_at = e ? atol(e) : -1; }
      if ((long)port_vsync_count == force_at) port_test_force_battle = 1;
      static long warp_at = -2; static int warp_m, warp_e;   /* WARP=cuadro,mapa,salida */
      if (warp_at == -2) { const char *e = getenv("WARP"); warp_at = -1; if (e) sscanf(e, "%ld,%d,%d", &warp_at, &warp_m, &warp_e); }
      if ((long)port_vsync_count == warp_at) { extern int port_test_warp_map, port_test_warp_exit; port_test_warp_map = warp_m; port_test_warp_exit = warp_e; }
      test_battle_tick(); }
    touches();
    { extern int panel_poll(void); panel_poll(); }
    if (cap_every && port_vsync_count % cap_every == 0) capture();
    static long dump_at = -2;
    if (dump_at == -2) { const char *e = getenv("VRAMDUMP"); dump_at = e ? atol(e) : -1; }
    if ((long)port_vsync_count == dump_at) {   /* VRAMDUMP=cuadro: la VRAM entera a vram.bin */
        FILE *f = fopen("vram.bin", "wb");
        if (f) { fwrite(port_gpu_vram(), 2, 1024 * 512, f); fclose(f); }
    }
    if (port_vsync_count >= max_frames) { if (wav) { wav_header(); fclose(wav); }
        capture(); fprintf(stderr, "fin: %u cuadros\n", port_vsync_count); exit(0); }
}

/* acceso a la página 0: se anota, se abre la página, se ejecuta esa sola instrucción (paso a paso) y se cierra */
static uintptr_t null_seen[256];
static int n_null_seen;
#ifdef __i386__
uintptr_t host_watch_lo, host_watch_hi;   /* (debug) writes to [lo,hi) are reported: the page is read-only */
static int watch_stepping;
static void null_access(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    uintptr_t addr = (uintptr_t)si->si_addr, ip = (uintptr_t)uc->uc_mcontext.gregs[REG_EIP];
    if (host_watch_lo && (addr & ~0xFFFu) == (host_watch_lo & ~0xFFFu)) {
        if (addr >= host_watch_lo && addr < host_watch_hi) fprintf(stderr, "WATCH: escritura en %#lx desde %#lx (cuadro %u)\n", (unsigned long)addr, (unsigned long)ip, port_vsync_count);
        mprotect((void *)(host_watch_lo & ~0xFFFu), 4096, PROT_READ | PROT_WRITE);
        watch_stepping = 1;
        uc->uc_mcontext.gregs[REG_EFL] |= 0x100;
        return;
    }
    if (addr >= 0x10000) { signal(SIGSEGV, SIG_DFL); fprintf(stderr, "CUELGUE: acceso a %#lx en %#lx\n", (unsigned long)addr, (unsigned long)ip); return; }
    int known = 0;
    for (int i = 0; i < n_null_seen; i++) known |= null_seen[i] == ip;
    if (!known && n_null_seen < 256) {
        null_seen[n_null_seen++] = ip;
        fprintf(stderr, "NULO: acceso a %#lx en %#lx (cuadro %u)\n", (unsigned long)addr, (unsigned long)ip, port_vsync_count);
    }
    mprotect(NULL, 0x10000, PROT_READ | PROT_WRITE);
    uc->uc_mcontext.gregs[REG_EFL] |= 0x100;   /* paso a paso */
    (void)sig;
}
static void null_step(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    if (watch_stepping) { watch_stepping = 0; mprotect((void *)(host_watch_lo & ~0xFFFu), 4096, PROT_READ); uc->uc_mcontext.gregs[REG_EFL] &= ~0x100; return; }
    mprotect(NULL, 0x10000, PROT_NONE);
    uc->uc_mcontext.gregs[REG_EFL] &= ~0x100;
    (void)sig; (void)si;
}
#endif

static uint8_t game_stack[1 << 20] __attribute__((aligned(16)));
static void *game_thread(void *a) {
    (void)a;
    port_sys_init();
    game_main();
    fprintf(stderr, "game_main volvió\n");
    exit(0);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "uso: %s DISCO [CUADROS] [CAPTURA_CADA] [botones]\n", argv[0]); return 1; }
    disc = fopen(argv[1], "rb");
    if (!disc) { perror(argv[1]); return 1; }
    fseek(disc, 0, SEEK_END);
    long sz = ftell(disc);
    disc_raw = sz % 2352 == 0 && sz % 2048 != 0 ? 1 : (strstr(argv[1], ".bin") != NULL);
    disc_secs = (uint32_t)(sz / (disc_raw ? 2352 : 2048));
    if (argc > 2) max_frames = (uint32_t)atoi(argv[2]);
    if (argc > 3) cap_every = (uint32_t)atoi(argv[3]);
    if (argc > 4) parse_presses(argv[4]);
    /* en la PS1 leer de un puntero nulo no falla (en la dirección 0 está el núcleo): algunas partes del juego lo
     * hacen. En la 3DS eso es un cuelgue, así que acá se detecta: la página 0 existe pero sin permiso; cada acceso
     * se anota (una vez por instrucción) y se deja pasar leyendo ceros. Hay que corregirlos en tools_patch_src.py. */
#ifdef __i386__
    if (mmap(NULL, 0x10000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != NULL)
        fprintf(stderr, "aviso: no se pudo poner memoria en la dirección 0\n");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = null_access;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sa.sa_sigaction = null_step;
    sigaction(SIGTRAP, &sa, NULL);
#else   /* otras máquinas (ARM con qemu): memoria con ceros en la dirección 0, sin detección */
    mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
#endif
    mkdir("capturas", 0777);
    { extern int port_test_battle; port_test_battle = getenv("PRUEBA") != NULL; }
    if (getenv("WAV") && (wav = fopen(getenv("WAV"), "wb"))) wav_header();
    if ((uintptr_t)game_stack + sizeof game_stack > 0x1000000) fprintf(stderr, "aviso: la pila del juego está sobre 16 MB\n");
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstack(&at, game_stack, sizeof game_stack);
    pthread_t th;
    pthread_create(&th, &at, game_thread, NULL);
    pthread_join(th, NULL);
    return 0;
}
