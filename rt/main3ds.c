/* El sistema en la 3DS: arranque, disco, pantalla de arriba, botones, tiempo y la pantalla de abajo.
 *
 * El juego corre en el hilo principal pero sobre una pila propia (game_stack, dentro del programa): el juego guarda
 * direcciones de 24 bits en sus listas de dibujo, así que todo lo suyo tiene que estar debajo de 16 MB, y la pila
 * normal de la 3DS está más arriba. El programa se carga en 0x00100000.
 *
 * Cada refresco que pide el juego (port_vsync) se presenta la imagen de la PS1 si cambió, se espera el refresco real
 * de la 3DS (si el juego no va atrasado) y se leen los botones.
 *
 * Archivos en la SD (sdmc:/3ds/dw1/): dw1.bin (el disco, .bin o .iso), tarjeta1.mcd (la tarjeta de memoria). */
#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "port.h"

int game_main(void);
void port_call_on_stack(void (*fn)(void), void *stack_top);   /* rt/stack.s */
void port_resume(CpuRegisters *regs) __attribute__((noreturn));
void port_run_vsync_callback(void);
uint32_t port_gpu_disp_seq(void);
int port_gpu_thread_start(int use_chip);
void port_gpu_present(int x, int y, int w, int h, int enabled);
extern int port_hw;
void port_gpu_sync(void);
#define port_gpu_sync_public port_gpu_sync

#define DIR "sdmc:/3ds/dw1"
volatile uint32_t port_vsync_count;
const char *port_save_dir(void) { return DIR; }

/* ---- registro: a la pantalla de abajo y a log.txt ---- */
static FILE *logf;
static int panel_started;
void port_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (!panel_started) printf("%s", buf);   /* once the panel owns the bottom screen, only log.txt */
    if (!logf) logf = fopen(DIR "/log.txt", "w");
    if (logf) { fputs(buf, logf); fflush(logf); }
}
void port_gpu_thread_stop(void);
int port_audio_start(void);
int port_audio_running(void);
void snd_render(int16_t *out, int frames);
void port_audio_stop(void);
void port_exit(int code) {
    port_audio_stop();
    port_gpu_thread_stop();
    if (logf) fclose(logf);
    gfxExit();
    exit(code);
}

/* ---- el disco ---- */
static FILE *disc;
static int disc_raw;
static uint32_t disc_secs;
static uint8_t raw_buf[32 * 2352];
int port_disc_read(uint32_t lba, uint32_t count, void *buf) {
    uint8_t *o = buf;
    if (lba + count > disc_secs) return 0;
    if (!disc_raw) {
        fseek(disc, (long)lba * 2048, SEEK_SET);
        return fread(o, 2048, count, disc) == count;
    }
    while (count) {   /* .bin: sectores de 2352 bytes, los datos desde el byte 24; de a tandas de 32 */
        uint32_t n = count > 32 ? 32 : count;
        fseek(disc, (long)lba * 2352, SEEK_SET);
        if (fread(raw_buf, 2352, n, disc) != n) return 0;
        for (uint32_t i = 0; i < n; i++) memcpy(o + i * 2048, raw_buf + i * 2352 + 24, 2048);
        o += n * 2048; lba += n; count -= n;
    }
    return 1;
}
uint32_t port_disc_sectors(void) { return disc_secs; }
/* whole sectors (the movies: their audio needs them), read 32 at a time into a small cache: one read of the SD per
 * 32 sectors instead of a seek (and a refill of the file buffer) per sector */
static uint8_t raw_cache[32 * 2352];
static uint32_t raw_first = 0xFFFFFFFF, raw_count;
int port_disc_read_raw(uint32_t lba, void *buf) {
    if (!disc_raw || lba >= disc_secs) return 0;
    if (lba < raw_first || lba >= raw_first + raw_count) {
        uint32_t n = disc_secs - lba < 32 ? disc_secs - lba : 32;
        fseek(disc, (long)lba * 2352, SEEK_SET);
        raw_count = (uint32_t)fread(raw_cache, 2352, n, disc);
        raw_first = lba;
        if (!raw_count) { raw_first = 0xFFFFFFFF; return 0; }
    }
    memcpy(buf, raw_cache + (lba - raw_first) * 2352, 2352);
    return 1;
}

/* ---- botones: 3DS -> mando de PS1 (formato de PadRead, 1 = apretado) ---- */
static uint16_t pad;
uint16_t port_pad_buttons(void) { return pad; }
static void read_buttons(void) {
    hidScanInput();
    u32 k = hidKeysHeld();
    uint16_t m = 0;
    if (k & KEY_A) m |= 1 << 5;          /* círculo (aceptar en la versión japonesa) */
    if (k & KEY_B) m |= 1 << 6;          /* cruz */
    if (k & KEY_X) m |= 1 << 4;          /* triángulo */
    if (k & KEY_Y) m |= 1 << 7;          /* cuadrado */
    if (k & KEY_L) m |= 1 << 2;          /* L1 */
    if (k & KEY_R) m |= 1 << 3;          /* R1 */
    if (k & KEY_ZL) m |= 1 << 0;         /* L2 (New 3DS) */
    if (k & KEY_ZR) m |= 1 << 1;         /* R2 (New 3DS) */
    if (k & KEY_START) m |= 1 << 11;
    if (k & KEY_SELECT) m |= 1 << 8;
    if (k & KEY_UP) m |= 1 << 12;        /* cruceta y palanca */
    if (k & KEY_RIGHT) m |= 1 << 13;
    if (k & KEY_DOWN) m |= 1 << 14;
    if (k & KEY_LEFT) m |= 1 << 15;
    pad = m;
}

/* ---- pantalla de arriba: la imagen de la PS1 (15 bits BGR) -> 400x240 RGB565 ---- */
static uint16_t lut[32768];
static void make_lut(void) {
    for (int c = 0; c < 32768; c++) {
        int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        lut[c] = (uint16_t)(r << 11 | (g << 1 | g >> 4) << 5 | b);
    }
}
static void present(void) {
    int x, y, w, h, rgb24, en;
    port_gpu_display(&x, &y, &w, &h, &rgb24, &en);
    uint16_t *fb = (uint16_t *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);   /* columnas de 240, de abajo arriba */
    const uint16_t *v = port_gpu_vram();
    if (!en || w <= 0 || h <= 0 || !v) { memset(fb, 0, 400 * 240 * 2); gfxSwapBuffers(); return; }
    int ystep = h > 256 ? 2 : 1, rows = h / ystep;
    if (rows > 240) rows = 240;
    int outw = w > 400 ? 400 : w, x0 = (400 - outw) / 2, y0 = (240 - rows) / 2;
    uint32_t xstep = (uint32_t)(w << 16) / (uint32_t)outw;   /* 16.16: >1 si hay que achicar */
    memset(fb, 0, 400 * 240 * 2);
    for (int i = 0; i < outw; i++) {
        uint16_t *col = fb + (x0 + i) * 240 + (239 - y0);
        int sx = (int)((i * xstep) >> 16);
        if (rgb24) {
            for (int j = 0; j < rows; j++) {
                const uint8_t *row = (const uint8_t *)&v[((y + j * ystep) & 511) * 1024];
                int o = (x * 2 + sx * 3) & 2047;
                uint8_t r = row[o], g = row[(o + 1) & 2047], b = row[(o + 2) & 2047];
                col[-j] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
            }
        } else {
            const uint16_t *src = &v[(x + sx) & 1023];
            for (int j = 0; j < rows; j++) col[-j] = lut[src[((y + j * ystep) & 511) * 1024] & 0x7FFF];
        }
    }
    gfxSwapBuffers();
}

/* ---- pantalla de abajo: su luz se apaga tras un rato sin tocarla y se prende al tocar ---- */
#define LIGHT_OFF_AFTER (60 * 60)   /* refrescos: un minuto */
static uint32_t last_touch;
static int light_on = 1, touch_woke;   /* touch_woke: this touch only turned the light on (it does not press a tab) */
static void bottom_light(void) {
    if (hidKeysHeld() & KEY_TOUCH) {
        last_touch = port_vsync_count;
        if (!light_on) { GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTTOM); light_on = 1; touch_woke = 1; }
    } else if (light_on && port_vsync_count - last_touch > LIGHT_OFF_AFTER) {
        GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTTOM);
        light_on = 0;
    }
}
/* combate (BTL_REL, 1) y curling (KAR_REL, 5): la luz de abajo se prende sola */
void port_bottom_light_on(void);
void port_overlay_event(int ovl) { if (ovl == 1 || ovl == 5) port_bottom_light_on(); }
void port_bottom_light_on(void) { last_touch = port_vsync_count; if (!light_on) { GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTTOM); light_on = 1; } }

/* ---- el panel de la pantalla de abajo (ui/panel.c): datos del compañero, técnicas, combate, info ----
 * Se dibuja en un búfer de 320x240 cada 10 refrescos (o al tocar) y se copia girado a la pantalla de abajo
 * (un solo búfer, RGB565, columnas de 240 de abajo arriba) solo si cambió. */
int panel_render(uint16_t *buf);
void panel_touch(int x, int y);
int panel_poll(void);
int panel_in_battle(void);
extern uint32_t panel_info_fps, panel_info_battery, panel_info_charging;
extern uint32_t panel_info_core0, panel_info_core1, panel_info_chipwait, panel_info_tex, panel_info_panel, panel_info_maxgap;   /* en décimas de % (maxgap en décimas de ms) */
static u64 panel_ticks;
static int panel_dirty;   /* the panel changed: with the game standing still (pause) the screens are shown again so it is seen at once */
static uint16_t panel_buf[320 * 240];
static uint32_t panel_next, fps_t0, fps_frames, batt_next;
static void panel_update(int changed_picture) {
    if (changed_picture) fps_frames++;
    if (port_vsync_count - fps_t0 >= 60) { panel_info_fps = fps_frames * 60 / (port_vsync_count - fps_t0); fps_frames = 0; fps_t0 = port_vsync_count; }
    if ((int32_t)(port_vsync_count - batt_next) >= 0) {   /* la batería: cada 5 segundos */
        u8 lvl = 0, chg = 0;
        PTMU_GetBatteryLevel(&lvl);
        PTMU_GetBatteryChargeState(&chg);
        panel_info_battery = lvl; panel_info_charging = chg;
        batt_next = port_vsync_count + 300;
    }
    int touched = 0;
    if (panel_poll()) { touched = 1; port_bottom_light_on(); }   /* the buttons on the bottom screen */
    if (touch_woke) { touch_woke = 0; touched = 1; }   /* redraw now, but the touch does not change the tab */
    else if (hidKeysDown() & KEY_TOUCH) {
        touchPosition t;
        hidTouchRead(&t);
        panel_touch(t.px, t.py);
        touched = 1;
    }
    if (panel_in_battle()) port_bottom_light_on();   /* en combate la luz de abajo queda prendida */
    /* con la luz apagada no se ve: se dibuja una vez por segundo nada más (en un emulador la pantalla no se apaga y
     * se vería congelada) */
    if (!touched && (int32_t)(port_vsync_count - panel_next) < 0) return;
    panel_next = port_vsync_count + (light_on ? 10 : 60);
    u64 pt0 = svcGetSystemTick();
    int changed = panel_render(panel_buf);
    panel_ticks += svcGetSystemTick() - pt0;
    if (!changed) return;
    panel_dirty = 1;
    uint16_t *fb = (uint16_t *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    for (int x = 0; x < 320; x++) {
        uint16_t *col = fb + x * 240 + 239;
        const uint16_t *src = panel_buf + x;
        for (int y = 0; y < 240; y++) col[-y] = src[y * 320];
    }
    GSPGPU_FlushDataCache(fb, 320 * 240 * 2);
}

void test_battle_tick(void);   /* ui/prueba.c */
extern int port_test_battle;
/* ---- rendimiento.csv: cada 10 segundos, imágenes por segundo, cuánto trabajan los dos núcleos y la batería ---- */
extern uint32_t port_gpu_busy_ticks, port_gpu_wait_ticks, hw_ticks_gpuwait, hw_ticks_texconv;
static u64 perf_wait, perf_t0;
static uint32_t perf_v0, perf_pics, perf_gpu0, perf_gw0, perf_hw0, perf_tc0;
static u64 pi_wait, pi_t0, pi_last, pi_maxgap;
static uint32_t pi_v0, pi_gpu0, pi_hw0, pi_tc0;
static void panel_stats(void) {   /* the panel's "i" tab: the same measures as rendimiento.csv, every 2 seconds */
    u64 now = svcGetSystemTick();
    if (pi_last && now - pi_last > pi_maxgap) pi_maxgap = now - pi_last;
    pi_last = now;
    if (!pi_t0) { pi_t0 = now; pi_v0 = port_vsync_count; pi_gpu0 = port_gpu_busy_ticks; pi_hw0 = hw_ticks_gpuwait; pi_tc0 = hw_ticks_texconv; pi_wait = 0; panel_ticks = 0; return; }
    if (port_vsync_count - pi_v0 < 120) return;
    double total = (double)(now - pi_t0);
    panel_info_core0 = (uint32_t)(1000 - 1000 * (double)pi_wait / total);
    panel_info_core1 = (uint32_t)(1000 * (double)(port_gpu_busy_ticks - pi_gpu0) / total);
    panel_info_chipwait = (uint32_t)(1000 * (double)(hw_ticks_gpuwait - pi_hw0) / total);
    panel_info_tex = (uint32_t)(1000 * (double)(hw_ticks_texconv - pi_tc0) / total);
    panel_info_panel = (uint32_t)(1000 * (double)panel_ticks / total);
    panel_info_maxgap = (uint32_t)((double)pi_maxgap * 10000.0 / SYSCLOCK_ARM11);
    pi_t0 = now; pi_v0 = port_vsync_count; pi_gpu0 = port_gpu_busy_ticks; pi_hw0 = hw_ticks_gpuwait; pi_tc0 = hw_ticks_texconv; pi_wait = 0; panel_ticks = 0; pi_maxgap = 0;
}
static void perf_update(int new_picture) {
    panel_stats();
    perf_pics += new_picture;
    if (!perf_t0) { perf_t0 = svcGetSystemTick(); perf_v0 = port_vsync_count; perf_gpu0 = port_gpu_busy_ticks; perf_gw0 = port_gpu_wait_ticks; perf_hw0 = hw_ticks_gpuwait; perf_tc0 = hw_ticks_texconv; perf_wait = 0; return; }
    if (port_vsync_count - perf_v0 < 600) return;
    u64 now = svcGetSystemTick(), total = now - perf_t0;
    double secs = (double)total / SYSCLOCK_ARM11;
    FILE *f = fopen(DIR "/rendimiento.csv", "a");
    if (f) {
        fseek(f, 0, SEEK_END);
        if (ftell(f) == 0) fprintf(f, "segundos,imagenes_por_segundo,nucleo0_ocupado_pct,nucleo0_esperando_dibujo_pct,nucleo1_dibujo_pct,nucleo1_esperando_chip_pct,nucleo1_texturas_pct,bateria_pct,cargando\n");
        fprintf(f, "%u,%.1f,%d,%d,%d,%d,%d,%u,%u\n", (unsigned)(port_vsync_count / 60), perf_pics / secs,
                (int)(100 - 100 * (double)perf_wait / (double)total), (int)(100 * (double)(port_gpu_wait_ticks - perf_gw0) / (double)total),
                (int)(100 * (double)(port_gpu_busy_ticks - perf_gpu0) / (double)total),
                (int)(100 * (double)(hw_ticks_gpuwait - perf_hw0) / (double)total), (int)(100 * (double)(hw_ticks_texconv - perf_tc0) / (double)total),
                (unsigned)panel_info_battery * 20, (unsigned)panel_info_charging);
        fclose(f);
    }
    perf_t0 = now; perf_v0 = port_vsync_count; perf_gpu0 = port_gpu_busy_ticks; perf_gw0 = port_gpu_wait_ticks; perf_hw0 = hw_ticks_gpuwait; perf_tc0 = hw_ticks_texconv; perf_wait = 0; perf_pics = 0;
}

/* ---- el tiempo: un contador de refrescos reales de la pantalla ---- */
static volatile uint32_t hw_vblanks;
static uint32_t seen_vblanks, last_disp_seq, last_present;
static void on_vblank(void *arg) { (void)arg; hw_vblanks++; }
u32 C3D_FrameCounter(int id);
static uint32_t vblanks(void) { return port_hw ? C3D_FrameCounter(0) : hw_vblanks; }

void port_vsync(void) {
    if (!aptMainLoop()) port_exit(0);
    uint32_t seq = port_gpu_disp_seq();
    int new_picture = seq != last_disp_seq;
    if (seq != last_disp_seq || port_vsync_count - last_present >= 30 || (panel_dirty && port_vsync_count - last_present >= 6)) {
        panel_dirty = 0;
        last_disp_seq = seq;
        last_present = port_vsync_count;
        if (port_hw) {   /* the chip has the picture: it shows it (in order with the drawing) */
            int x, y, w, h, rgb24, en;
            port_gpu_display(&x, &y, &w, &h, &rgb24, &en);
            port_gpu_present(x, y, w, h, en ? (rgb24 ? 3 : 1) : 0);   /* 3: 24 bits (the movies) */
        } else present();
    }
    if (vblanks() == seen_vblanks) {   /* el juego va a tiempo: esperar el refresco */
        u64 w0 = svcGetSystemTick();
        gspWaitForVBlank();
        { u64 dw = svcGetSystemTick() - w0; perf_wait += dw; pi_wait += dw; }
    }
    uint32_t now = vblanks(), d = now - seen_vblanks;
    if (d == 0) d = 1;
    if (d > 4) d = 4;   /* tras una pausa larga (menú HOME, carga) no adelantar demasiado */
    seen_vblanks = now;
    port_vsync_count += d;
    read_buttons();
    if (!port_audio_running()) { static int16_t junk[2 * 800]; snd_render(junk, 735); }   /* sin salida de audio: la música avanza igual */
    if ((hidKeysHeld() & (KEY_SELECT | KEY_L)) == (KEY_SELECT | KEY_L) && (hidKeysDown() & (KEY_SELECT | KEY_L))) {
        FILE *f = fopen(DIR "/vram.bin", "wb");   /* SELECT + L: la VRAM de la PS1 a vram.bin (para diagnosticar) */
        if (f) { port_gpu_sync_public(); fwrite(port_gpu_vram(), 2, 1024 * 512, f); fclose(f); port_log("VRAM guardada\n"); }
    }
    bottom_light();
    if (panel_started) panel_update(new_picture);
    perf_update(new_picture);
    test_battle_tick();
    port_run_vsync_callback();
}

/* ---- lecturas de punteros nulos: en la PS1 no fallan (en la dirección 0 está el núcleo). Si el sistema entrega
 * la excepción al programa (3DS real con Luma3DS), una lectura de las primeras direcciones da 0 y se sigue. ---- */
static uint8_t exc_stack[0x2000] __attribute__((aligned(8)));
static uint32_t null_reads;
static void on_exception(ERRF_ExceptionInfo *ex, CpuRegisters *r) {
    if (ex->type == ERRF_EXCEPTION_DATA_ABORT && ex->far < 0x10000 && !(r->cpsr & 0x20)) {
        uint32_t ins = *(uint32_t *)r->pc;
        int rd = (ins >> 12) & 15;
        int is_ldr = (ins & 0x0C100000) == 0x04100000;                                  /* LDR/LDRB */
        int is_ldrh = (ins & 0x0E100090) == 0x00100090 && (ins & 0x60);                /* LDRH/LDRSB/LDRSH */
        int is_str = (ins & 0x0C100000) == 0x04000000 || ((ins & 0x0E100090) == 0x00000090 && (ins & 0x60));
        if ((is_ldr || is_ldrh) && rd != 15) { r->r[rd] = 0; null_reads++; r->pc += 4; port_resume(r); }
        if (is_str) { null_reads++; r->pc += 4; port_resume(r); }
    }
    consoleInit(GFX_BOTTOM, NULL);
    printf("\x1b[31mCUELGUE\x1b[0m tipo %d\n pc %08lx  dir %08lx\n lr %08lx  sp %08lx\n", (int)ex->type,
           (unsigned long)r->pc, (unsigned long)ex->far, (unsigned long)r->lr, (unsigned long)r->sp);
    printf("\nAnotá estos números y avisá.\nSTART para salir.\n");
    if (logf) { fprintf(logf, "CUELGUE tipo %d pc %08lx dir %08lx lr %08lx\n", (int)ex->type, (unsigned long)r->pc,
                        (unsigned long)ex->far, (unsigned long)r->lr); fclose(logf); logf = NULL; }
    for (;;) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
    gfxExit();
    exit(1);
}

/* ---- arranque ---- */
static uint8_t game_stack[1 << 20] __attribute__((aligned(16)));
static void run_game(void) {
    port_sys_init();
    panel_started = 1;   /* desde acá la pantalla de abajo es del panel (los mensajes van a log.txt) */
    game_main();
}

static void fail(const char *msg) {
    if (panel_started) consoleInit(GFX_BOTTOM, NULL);
    printf("\n\x1b[31m%s\x1b[0m\n\nSTART para salir.\n", msg);
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gspWaitForVBlank();
    }
    gfxExit();
    exit(1);
}

int main(void) {
    osSetSpeedupEnable(true);   /* New 3DS: 804 MHz */
    gfxInitDefault();
    gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_TOP, true);
    consoleInit(GFX_BOTTOM, NULL);
    gspLcdInit();
    ptmuInit();
    printf("Digimon World - port nativo para 3DS\n\n");
    mkdir(DIR, 0777);

    disc = fopen(DIR "/dw1.bin", "rb");
    if (!disc) fail("No encuentro el disco:\n  sdmc:/3ds/dw1/dw1.bin\n(la imagen del juego, .bin o .iso\n renombrada)");
    setvbuf(disc, NULL, _IOFBF, 64 * 1024);
    fseek(disc, 0, SEEK_END);
    long sz = ftell(disc);
    disc_raw = sz % 2352 == 0 && sz % 2048 != 0;
    if (sz % 2352 == 0 && sz % 2048 == 0) {   /* las dos medidas sirven: mirar la cabecera de sector */
        uint8_t sync[12];
        fseek(disc, 0, SEEK_SET);
        disc_raw = fread(sync, 1, 12, disc) == 12 && sync[0] == 0 && sync[1] == 0xFF && sync[11] == 0;
    }
    disc_secs = (uint32_t)(sz / (disc_raw ? 2352 : 2048));
    printf("Disco: %lu sectores (%s)\n", (unsigned long)disc_secs, disc_raw ? ".bin" : ".iso");
    if ((uintptr_t)game_stack + sizeof game_stack > 0x1000000) fail("La pila del juego quedó sobre 16 MB");

    make_lut();
    int two_cores = 0;
    hidScanInput();
    /* R al arrancar: todo en un núcleo (sin chip); Y: dibujo con el procesador (Unai) en el segundo núcleo */
    if (!(hidKeysHeld() & KEY_R)) two_cores = port_gpu_thread_start(!(hidKeysHeld() & KEY_Y));
    if (port_hw) gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);   /* citro3d's output to the screen */
    printf("Dibujo: %s\n", port_hw ? "chip grafico (segundo nucleo)" : two_cores ? "procesador, segundo nucleo" : "procesador, mismo nucleo");
    hidScanInput();
    /* SELECT al arrancar (o el archivo prueba_combate.txt): modo prueba de combate (ui/prueba.c) */
    struct stat st;
    if ((hidKeysHeld() & KEY_SELECT) || stat(DIR "/prueba_combate.txt", &st) == 0) {
        port_test_battle = 1;
        printf("Modo prueba de combate: si\n");
        /* "mapa N salida" en el archivo: el primer L+R lleva a ese mapa (para probar con otros enemigos) */
        FILE *f = fopen(DIR "/prueba_combate.txt", "r");
        if (f) { extern int port_test_warp_pending, port_test_warp_exit; int m, e = 0; if (fscanf(f, " mapa %d %d", &m, &e) >= 1) { port_test_warp_pending = m; port_test_warp_exit = e; } fclose(f); }
    }
    if (hidKeysHeld() & KEY_X) printf("Sonido: apagado (X)\n");   /* X al arrancar: sin sonido (para diagnosticar) */
    else printf("Sonido: %s\n", port_audio_start() ? "si" : "no (falta sdmc:/3ds/dspfirm.cdc)");
    if (!port_hw) gspSetEventCallback(GSPGPU_EVENT_VBlank0, on_vblank, NULL, false);   /* con el chip, el contador es de citro3d */
    threadOnException(on_exception, exc_stack + sizeof exc_stack, WRITE_DATA_TO_HANDLER_STACK);
    port_call_on_stack(run_game, game_stack + sizeof game_stack);
    port_exit(0);
}
