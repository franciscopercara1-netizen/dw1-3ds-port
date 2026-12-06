/* El parche al español (DW-Esp, sobre el disco japonés). Si el disco es el parcheado (port_esp = 1):
 *  - los datos que el parche cambia en el ejecutable y los overlays (textos, la letra, tablas, punteros) se copian
 *    al arrancar desde los archivos del propio disco, según los registros de gen/esp_records.c (tools/esp.py);
 *  - las instrucciones que cambia están en C con ESP(jp, es) (tools_patch_src.py).
 * port_ps1(dirección) da el lugar en el port de una dirección del programa principal de la PS1. */
#include <stdlib.h>
#include <string.h>
#include "port.h"

typedef struct { uint8_t minute, second, sector, track; } CdlLOC;
typedef struct { CdlLOC pos; u_long size; char name[16]; } CdlFILE;
CdlFILE *CdSearchFile(CdlFILE *fp, char *name);
int CdPosToInt(CdlLOC *p);

typedef struct { char *dst; char *target; uint32_t off, orig; uint16_t len; uint8_t file, ptr; } PortEspRecord;
typedef struct { uint32_t base, end; char *start; } PortPs1Range;
extern const char *const port_esp_files[];
extern const PortEspRecord port_esp_records[];
extern const int port_esp_record_count;
extern const PortPs1Range port_ps1_ranges[];
extern const int port_ps1_range_count;

int port_esp;

void *port_ps1(unsigned addr) {
    for (int i = 0; i < port_ps1_range_count; i++)
        if (addr >= port_ps1_ranges[i].base && addr < port_ps1_ranges[i].end)
            return port_ps1_ranges[i].start + (addr - port_ps1_ranges[i].base);
    static char nowhere[64];
    port_log("port_ps1: %08x no tiene lugar\n", addr);
    return nowhere;
}

/* reads a whole file of the disc (NULL if it is not there) */
static uint8_t *read_file(const char *name, uint32_t *size) {
    CdlFILE f;
    if (!CdSearchFile(&f, (char *)name)) return NULL;
    uint32_t secs = ((uint32_t)f.size + 2047) / 2048;
    uint8_t *buf = malloc(secs * 2048);
    if (buf && !port_disc_read((uint32_t)CdPosToInt(&f.pos), secs, buf)) { free(buf); buf = NULL; }
    *size = (uint32_t)f.size;
    return buf;
}

void port_esp_init(void) {
    uint32_t size;
    uint8_t *exe = read_file("\\SLPS_017.97;1", &size);
    /* the patched executable draws 8-pixel letters: drawString's "x += 12" became "x += 8" */
    port_esp = exe && size > 0x15B9C && exe[0x15B98] == 0x08 && exe[0x15B99] == 0x00 && exe[0x15B9A] == 0x22;
    free(exe);
    if (!port_esp) return;
    int applied = 0;
    for (int fi = 0; fi < 17; fi++) {
        uint8_t *data = read_file(port_esp_files[fi], &size);
        if (!data) continue;
        for (int i = 0; i < port_esp_record_count; i++) {
            const PortEspRecord *r = &port_esp_records[i];
            if (r->file != fi || r->off + r->len > size) continue;
            if (r->ptr) {
                uint32_t w;
                memcpy(&w, data + r->off, 4);
                if (w == r->orig) continue;
                memcpy(r->dst, &r->target, sizeof(char *));
            } else memcpy(r->dst, data + r->off, r->len);
            applied++;
        }
        free(data);
    }
    port_log("Parche al espanol: %d cambios\n", applied);
}
