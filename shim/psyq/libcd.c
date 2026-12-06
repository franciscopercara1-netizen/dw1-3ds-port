/* libcd: la lectora de CD de la PS1, sobre la imagen del disco (port_disc_read, sectores de 2048 bytes).
 *
 * En la PS1 una lectura es asíncrona: CdControl(Setloc) fija la posición, CdRead arranca, CdReadSync espera.
 * Acá CdRead lee todo en el momento y CdReadSync dice "terminado": el juego ve la misma secuencia, sin espera.
 * CdSearchFile busca en el sistema de archivos ISO 9660 del disco ("\DIR\ARCHIVO.EXT;1"). */
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"

typedef struct { u_char minute, second, sector, track; } CdlLOC;
typedef struct { CdlLOC pos; u_long size; char name[16]; } CdlFILE;
typedef void (*CdlCB)(u_char, u_char *);

static uint32_t cur_lba;           /* la posición fijada con Setloc */
static uint8_t cd_mode;
static int last_read_left;         /* sectores pendientes que informa CdReadSync */
static CdlCB read_cb;

static int bcd2i(u_char b) { return (b >> 4) * 10 + (b & 15); }
static u_char i2bcd(int i) { return (u_char)(((i / 10) << 4) | (i % 10)); }

int CdPosToInt(CdlLOC *p) { return (bcd2i(p->minute) * 60 + bcd2i(p->second)) * 75 + bcd2i(p->sector) - 150; }
CdlLOC *CdIntToPos(int i, CdlLOC *p) {
    i += 150;
    p->sector = i2bcd(i % 75);
    i /= 75;
    p->second = i2bcd(i % 60);
    p->minute = i2bcd(i / 60);
    return p;
}

int CdInit(void) { cur_lba = 0; cd_mode = 0; last_read_left = 0; return 1; }

/* comandos: 2 Setloc, 0x0E Setmode, 9 Pause, 0x15/0x16 SeekL/SeekP, 1 Nop, 6/0x1B ReadN/ReadS, 8 Stop */
int CdControl(u_char com, u_char *param, u_char *result) {
    switch (com) {
    case 2: case 0x15: case 0x16:
        if (param) cur_lba = (uint32_t)CdPosToInt((CdlLOC *)param);
        break;
    case 0x0E:
        if (param) cd_mode = param[0];
        break;
    case 6: case 0x1B:
        if (param) cur_lba = (uint32_t)CdPosToInt((CdlLOC *)param);
        break;
    default: break;
    }
    if (result) memset(result, 0, 8);
    return 1;
}
int CdControlB(u_char com, u_char *param, u_char *result) { return CdControl(com, param, result); }
int CdControlF(u_char com, u_char *param) { return CdControl(com, param, NULL); }

int CdRead(int sectors, u_long *buf, int mode) {
    (void)mode;
    if (sectors <= 0) return 1;
    if (!port_disc_read(cur_lba, (uint32_t)sectors, buf))
        port_log("CdRead: no se pudo leer el sector %u (%d)\n", (unsigned)cur_lba, sectors);
    cur_lba += (uint32_t)sectors;
    last_read_left = 0;
    if (read_cb) { u_char r[8] = { 0 }; read_cb(2 /* CdlComplete */, r); }
    return 1;
}
int CdReadSync(int mode, u_char *result) { (void)mode; if (result) memset(result, 0, 8); return last_read_left; }
CdlCB CdReadCallback(CdlCB f) { CdlCB o = read_cb; read_cb = f; return o; }
int CdSync(int mode, u_char *result) { (void)mode; if (result) memset(result, 0, 8); return 2; }
int CdSetDebug(int level) { (void)level; return 0; }
int CdMode(void) { return cd_mode; }

/* ---- ISO 9660 ---- */
static uint8_t *dir_cache;          /* los sectores de directorio leídos */

static int iso_find(uint32_t dir_lba, uint32_t dir_size, const char *name, size_t nlen, uint32_t *lba, uint32_t *size, int *is_dir) {
    uint32_t nsec = (dir_size + 2047) / 2048;
    uint8_t *d = malloc(nsec * 2048);
    if (!d || !port_disc_read(dir_lba, nsec, d)) { free(d); return 0; }
    for (uint32_t off = 0; off < nsec * 2048;) {
        uint8_t len = d[off];
        if (len == 0) { off = (off / 2048 + 1) * 2048; continue; }
        uint8_t nl = d[off + 32];
        const char *n = (const char *)&d[off + 33];
        size_t cmp = nl;
        if (cmp >= 2 && n[cmp - 2] == ';' && !memchr(name, ';', nlen)) cmp -= 2;   /* sin versión pedida */
        if (cmp == nlen) {
            size_t i;
            for (i = 0; i < nlen; i++) if (toupper((unsigned char)n[i]) != toupper((unsigned char)name[i])) break;
            if (i == nlen) {
                *lba = (uint32_t)d[off + 2] | d[off + 3] << 8 | d[off + 4] << 16 | (uint32_t)d[off + 5] << 24;
                *size = (uint32_t)d[off + 10] | d[off + 11] << 8 | d[off + 12] << 16 | (uint32_t)d[off + 13] << 24;
                *is_dir = (d[off + 25] & 2) != 0;
                free(d);
                return 1;
            }
        }
        off += len;
    }
    free(d);
    return 0;
}

CdlFILE *CdSearchFile(CdlFILE *fp, char *name) {
    uint8_t pvd[2048];
    (void)dir_cache;
    if (!port_disc_read(16, 1, pvd)) return NULL;
    uint32_t lba = (uint32_t)pvd[158] | pvd[159] << 8 | pvd[160] << 16 | (uint32_t)pvd[161] << 24;
    uint32_t size = (uint32_t)pvd[166] | pvd[167] << 8 | pvd[168] << 16 | (uint32_t)pvd[169] << 24;
    const char *p = name;
    int is_dir = 1;
    while (*p == '\\') p++;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\\') e++;
        if (!is_dir || !iso_find(lba, size, p, (size_t)(e - p), &lba, &size, &is_dir)) return NULL;
        p = e;
        while (*p == '\\') p++;
    }
    CdIntToPos((int)lba, &fp->pos);
    fp->size = size;
    const char *base = strrchr(name, '\\');
    base = base ? base + 1 : name;
    strncpy(fp->name, base, sizeof fp->name - 1);
    fp->name[sizeof fp->name - 1] = 0;
    return fp;
}

uint32_t port_cd_lba(void) { return cur_lba; }   /* stream.c: where CdRead2 starts */
