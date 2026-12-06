/* libmcrd: la tarjeta de memoria, guardada como una imagen de tarjeta de PS1 de 128 KB (port_save_dir()/tarjeta1.mcd,
 * el formato estándar que usan los emuladores: sirve para pasar partidas). La tarjeta 2 (tarjeta2.mcd) está puesta solo
 * si ese archivo existe (el modo Coliseo la usa para el Digimon del segundo jugador).
 *
 * La tarjeta tiene 16 bloques de 8 KB. El bloque 0 es el índice: 15 entradas de 128 bytes (una por bloque de datos)
 * con el estado (0x51 primer bloque de un archivo, 0x52 del medio, 0x53 último, 0xA0 libre), el tamaño, el bloque
 * siguiente y el nombre. Cada entrada termina con un byte de control (XOR de los otros 127).
 *
 * En la PS1 las operaciones son asíncronas: MemCardExist/Accept/ReadFile/WriteFile se "registran" (devuelven 1) y
 * MemCardSync entrega el resultado (1 = terminado, con el comando y el error). Acá se hacen en el momento y el
 * resultado queda guardado para el próximo MemCardSync. CreateFile, DeleteFile y GetDirentry son inmediatas. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "port.h"

#define McErrNone 0
#define McErrCardNotExist 1
#define McErrFileNotExist 5
#define McErrAlreadyExist 6
#define McErrBlockFull 7

#define BLOCK 8192
struct DIRENTRY { char name[20]; long attr; long size; struct DIRENTRY *next; long head; char system[4]; };

static uint8_t cards[2][16 * BLOCK];
static uint8_t *card = cards[0];
static int cur, loaded_c[2];
#define loaded loaded_c[cur]
static int pending, pend_cmd, pend_res;
static void done(int cmd, int res) { pending = 1; pend_cmd = cmd; pend_res = res; }
static void card_path(char *out, size_t n) { snprintf(out, n, "%s/tarjeta%d.mcd", port_save_dir(), cur + 1); }
/* chooses the card of chan (0x00 = slot 1, 0x10 = slot 2); 1 if it is inserted */
static int card_ok(long chan) {
    cur = (chan >> 4) & 1;
    card = cards[cur];
    if (cur == 0) return 1;
    char p[256];
    card_path(p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}
static uint8_t *entry(int b) { return &card[b * 128]; }   /* the index entry of data block b (1..15) */
static void seal(uint8_t *e) { uint8_t x = 0; for (int i = 0; i < 127; i++) x ^= e[i]; e[127] = x; }

static void format(void) {
    memset(card, 0, (16 * BLOCK));
    card[0] = 'M'; card[1] = 'C'; seal(card);
    for (int b = 1; b < 16; b++) {
        uint8_t *e = entry(b);
        e[0] = 0xA0; e[8] = e[9] = 0xFF;
        seal(e);
    }
    for (int i = 16; i < 36; i++) {   /* the list of broken frames: empty */
        uint8_t *e = &card[i * 128];
        e[0] = e[1] = e[2] = e[3] = 0xFF; e[8] = e[9] = 0xFF;
        seal(e);
    }
    memcpy(&card[63 * 128], card, 128);
}
static void load(void) {
    if (loaded) return;
    loaded = 1;
    char p[256];
    card_path(p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (f) {
        size_t n = fread(card, 1, (16 * BLOCK), f);
        fclose(f);
        if (n == (16 * BLOCK) && card[0] == 'M' && card[1] == 'C') return;
    }
    format();
}
static void save(void) {
    char p[256];
    mkdir(port_save_dir(), 0777);
    card_path(p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) { port_log("tarjeta: no se pudo escribir %s\n", p); return; }
    fwrite(card, 1, (16 * BLOCK), f);
    fclose(f);
}

static int find(const char *name) {
    for (int b = 1; b < 16; b++) {
        uint8_t *e = entry(b);
        if (e[0] == 0x51 && !strncmp((const char *)e + 10, name, 20)) return b;
    }
    return 0;
}
static int next_block(int b) { uint16_t n = (uint16_t)(entry(b)[8] | entry(b)[9] << 8); return n == 0xFFFF ? 0 : n + 1; }

/* copies bytes at offset ofs of the file that starts at block b (to_card: 1 = into the card) */
static int file_io(int b, uint8_t *buf, long ofs, long bytes, int to_card) {
    while (bytes > 0 && b) {
        if (ofs >= BLOCK) { ofs -= BLOCK; b = next_block(b); continue; }
        long n = BLOCK - ofs < bytes ? BLOCK - ofs : bytes;
        uint8_t *d = &card[b * BLOCK + ofs];
        if (to_card) memcpy(d, buf, (size_t)n); else memcpy(buf, d, (size_t)n);
        buf += n; bytes -= n; ofs = 0;
        b = next_block(b);
    }
    return bytes <= 0;
}

void MemCardInit(long val) { (void)val; card_ok(0); load(); }
void MemCardEnd(void) {}
void MemCardStart(void) {}
void MemCardStop(void) {}

long MemCardSync(long mode, long *cmds, long *rslt) {
    (void)mode;
    if (!pending) return -1;
    pending = 0;
    if (cmds) *cmds = pend_cmd;
    if (rslt) *rslt = pend_res;
    return 1;
}
long MemCardExist(long chan) { done(1, card_ok(chan) ? McErrNone : McErrCardNotExist); return 1; }
long MemCardAccept(long chan) { int ok = card_ok(chan); if (ok) load(); done(2, ok ? McErrNone : McErrCardNotExist); return 1; }
long MemCardFormat(long chan) {
    if (!card_ok(chan)) return McErrCardNotExist;
    format(); save();
    return McErrNone;
}

long MemCardReadFile(long chan, char *file, unsigned long *adrs, long ofs, long bytes) {
    int ok = card_ok(chan);
    if (ok) load();
    int b = ok ? find(file) : 0;
    if (!card_ok(chan)) done(3, McErrCardNotExist);
    else if (!b) done(3, McErrFileNotExist);
    else done(3, file_io(b, (uint8_t *)adrs, ofs, bytes, 0) ? McErrNone : McErrFileNotExist);
    return 1;
}
long MemCardWriteFile(long chan, char *file, unsigned long *adrs, long ofs, long bytes) {
    int ok = card_ok(chan);
    if (ok) load();
    int b = ok ? find(file) : 0;
    if (!card_ok(chan)) done(4, McErrCardNotExist);
    else if (!b) done(4, McErrFileNotExist);
    else { int ok = file_io(b, (uint8_t *)adrs, ofs, bytes, 1); save(); done(4, ok ? McErrNone : McErrFileNotExist); }
    return 1;
}
long MemCardCreateFile(long chan, char *file, long blocks) {
    if (!card_ok(chan)) return McErrCardNotExist;
    load();
    if (find(file)) return McErrAlreadyExist;
    int free_b[15], n = 0;
    for (int b = 1; b < 16 && n < blocks; b++) if ((entry(b)[0] & 0xF0) == 0xA0) free_b[n++] = b;
    if (blocks <= 0 || n < blocks) return McErrBlockFull;
    for (int i = 0; i < n; i++) {
        uint8_t *e = entry(free_b[i]);
        memset(e, 0, 128);
        e[0] = i == 0 ? 0x51 : i == n - 1 ? 0x53 : 0x52;
        if (i == 0) {
            uint32_t sz = (uint32_t)n * BLOCK;
            e[4] = (uint8_t)sz; e[5] = (uint8_t)(sz >> 8); e[6] = (uint8_t)(sz >> 16);
            strncpy((char *)e + 10, file, 20);
        }
        uint16_t nx = i == n - 1 ? 0xFFFF : (uint16_t)(free_b[i + 1] - 1);
        e[8] = (uint8_t)nx; e[9] = (uint8_t)(nx >> 8);
        seal(e);
        memset(&card[free_b[i] * BLOCK], 0, BLOCK);
    }
    save();
    return McErrNone;
}
long MemCardDeleteFile(long chan, char *file) {
    if (!card_ok(chan)) return McErrCardNotExist;
    load();
    int b = find(file);
    if (!b) return McErrFileNotExist;
    while (b) {
        int nb = next_block(b);
        uint8_t *e = entry(b);
        e[0] = (uint8_t)(0xA0 | (e[0] & 0x0F));   /* deleted (the data stays, as on the PS1) */
        seal(e);
        b = nb;
    }
    save();
    return McErrNone;
}

/* names with '?' (one character) and '*' (the rest) as in the PS1 */
static int match(const char *pat, const char *s) {
    for (; *pat; pat++, s++) {
        if (*pat == '*') return 1;
        if (!*s || (*pat != '?' && *pat != *s)) return 0;
    }
    return *s == 0;
}
long MemCardGetDirentry(long chan, char *name, struct DIRENTRY *dir, long *files, long ofs, long max) {
    *files = 0;
    if (!card_ok(chan)) return McErrCardNotExist;
    load();
    long seen = 0;
    for (int b = 1; b < 16 && *files < max; b++) {
        uint8_t *e = entry(b);
        char nm[21];
        memcpy(nm, e + 10, 20); nm[20] = 0;
        if (e[0] != 0x51 || !match(name, nm)) continue;
        if (seen++ < ofs) continue;
        struct DIRENTRY *o = &dir[*files];
        memset(o, 0, sizeof *o);
        memcpy(o->name, nm, sizeof o->name);
        o->size = (long)(e[4] | e[5] << 8 | e[6] << 16);
        o->head = b;
        o->attr = 0x51;
        (*files)++;
    }
    return McErrNone;
}
