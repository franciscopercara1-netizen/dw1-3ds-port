/* libetc: el refresco de pantalla (VSync), el mando (PadRead) y las interrupciones (ResetCallback).
 *
 * VSync(0) espera el próximo refresco; VSync(n) con n > 1 espera hasta que pasen n refrescos desde la llamada
 * anterior (el juego usa VSync(3): 20 cuadros por segundo). Cada refresco lo hace port_vsync del sistema, que
 * además presenta la imagen y lee los botones. */
#include "port.h"

static uint32_t last_vsync;

int VSync(int mode) {
    if (mode < 0) return (int)port_vsync_count;
    if (mode == 1) return 0;   /* horizontal lines since the last refresh: not tracked */
    uint32_t target = last_vsync + (uint32_t)(mode > 1 ? mode : 1);
    do port_vsync(); while ((int32_t)(port_vsync_count - target) < 0);
    last_vsync = port_vsync_count;
    return (int)port_vsync_count;
}

static void (*vsync_cb)(void);
int VSyncCallback(void (*f)(void)) { vsync_cb = f; return 0; }
void port_run_vsync_callback(void) { if (vsync_cb) vsync_cb(); }

int ResetCallback(void) { return 0; }
int StopCallback(void) { return 0; }
int RestartCallback(void) { return 0; }
int CheckCallback(void) { return 0; }
long SetVideoMode(long mode) { (void)mode; return 0; }
long GetVideoMode(void) { return 0; }

/* the buttons in libetc's PadRead layout: controller 1 in the low 16 bits, 1 = pressed */
void PadInit(int mode) { (void)mode; }
/* On the PS1 the buttons are read by an interrupt every refresh, so a loop that only calls PadRead (the pause with
 * START: handlePause) sees them change. Here they are read in port_vsync: when PadRead is called many times in one
 * refresh, it is such a loop, and PadRead waits for the next refresh (the picture, the sound and the buttons go on,
 * and the 3DS sleeps instead of spinning) */
uint16_t port_pad2_buttons(void) __attribute__((weak));   /* el mando 2 (solo el arnés de PC) */
uint16_t port_panel_buttons(void) __attribute__((weak));  /* un botón "apretado" tocando el panel (ui/panel.c) */
uint32_t port_panel_pad(uint32_t raw) __attribute__((weak));   /* o los botones pasan por el panel */
int port_panel_hold(void) __attribute__((weak));   /* el menú de abajo movido con botones: el juego espera */
u_long PadRead(int id) {
    static uint32_t last_count, calls;
    (void)id;
    if (port_vsync_count != last_count) { last_count = port_vsync_count; calls = 0; }
    else if (++calls > 16) { port_vsync(); last_count = port_vsync_count; calls = 0; }
    /* the bottom menu moved with the buttons: the game waits here, the refresh goes on (ui/panel.c) */
    if (port_panel_hold && port_panel_pad)
        while (port_panel_hold()) { port_vsync(); last_count = port_vsync_count; if (!port_panel_hold()) break; (void)port_panel_pad(port_pad_buttons()); }
    uint32_t b = port_pad_buttons();
    if (port_panel_pad) b = port_panel_pad(b);   /* la pantalla de abajo puede tomar los botones (ui/panel.c) */
    else if (port_panel_buttons) b |= port_panel_buttons();
    return b | (uint32_t)(port_pad2_buttons ? port_pad2_buttons() : 0) << 16;   /* mando 2 arriba */
}
void PadStop(void) {}
