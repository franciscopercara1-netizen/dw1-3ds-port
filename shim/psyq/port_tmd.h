/* Un polígono de un TMD tal como lo entrega port_tmd_polys (shim/psyq/libgs.c) al panel (ui/panel.c), que dibuja con
 * ellos una figura chica del compañero. Solo tipos de stdint: lo incluyen el shim y el código del juego. */
#ifndef PORT_TMD_H
#define PORT_TMD_H
#include <stdint.h>
typedef struct {
    int nv, tex;                /* 3 o 4 vértices (los de 4 en orden Z: 0 1 / 2 3); con textura o no */
    const int16_t *v[4];        /* x, y, z de cada vértice (SVECTOR) */
    uint8_t uv[4][2];
    uint16_t clut, tpage;       /* como en la GPU */
    uint8_t rgb[3];             /* el color guardado (128 = neutro) */
} PortTmdPoly;
void port_tmd_polys(const void *tmdobj, void (*cb)(void *ctx, const PortTmdPoly *p), void *ctx);
#endif
