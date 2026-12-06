/* Los overlays (BTL_REL.BIN, ...): en la PS1, cargar uno vuelve a poner sus variables en el valor inicial (están
 * dentro del archivo). En el port el código y las variables ya están en el programa, así que al arrancar se guarda
 * una copia de las variables de cada overlay (los grupos que arma tools/layout_ld.py, en gen/ovl_table.c) y cuando
 * el juego carga un overlay se vuelven a poner (loadDynamicLibrary llama a port_overlay_loaded). */
#include <stdlib.h>
#include <string.h>
#include "port.h"

typedef struct { int ovl; char *start, *end; } PortOverlayRange;
extern const PortOverlayRange port_overlay_ranges[];
extern const int port_overlay_range_count;
static char **copies;

void port_overlay_snapshot(void) {
    copies = calloc((size_t)port_overlay_range_count + 1, sizeof *copies);
    for (int i = 0; i < port_overlay_range_count; i++) {
        const PortOverlayRange *r = &port_overlay_ranges[i];
        copies[i] = malloc((size_t)(r->end - r->start) + 1);
        memcpy(copies[i], r->start, (size_t)(r->end - r->start));
    }
}
void port_overlay_event(int ovl) __attribute__((weak));   /* the system can watch overlay loads (rt/main3ds.c) */
void port_overlay_loaded(int ovl) {
    if (port_overlay_event) port_overlay_event(ovl);
    if (!copies) return;
    for (int i = 0; i < port_overlay_range_count; i++) {
        const PortOverlayRange *r = &port_overlay_ranges[i];
        if (r->ovl == ovl) memcpy(r->start, copies[i], (size_t)(r->end - r->start));
    }
}
