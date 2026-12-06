/* lrrun: corre un .3dsx en el núcleo libretro de Azahar (emulador de 3DS) sin ventana, para probar el port.
 *   lrrun NUCLEO.so JUEGO.3dsx CUADROS CAPTURA_CADA "boton@cuadro,..."   (botones: a b x y l r start select arriba abajo izq der; toque:X:Y = tocar la pantalla de abajo)
 * Las capturas (las dos pantallas) van a lr_capturas/NNNNNN.ppm. La SD emulada es lr/save/Azahar/sdmc/. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "libretro.h"

static unsigned frame, maxf = 600, every = 60, fmt = RETRO_PIXEL_FORMAT_0RGB1555;
typedef struct { int id; unsigned at; } Press;
static Press presses[4096];
static int np;

static void logcb(enum retro_log_level l, const char *f, ...) {
    if (l < RETRO_LOG_WARN && !getenv("LRVERBOSE")) return;
    va_list ap; va_start(ap, f); vfprintf(stderr, f, ap); va_end(ap);
}
static bool env(unsigned cmd, void *data) {
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: ((struct retro_log_callback *)data)->log = logcb; return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: fmt = *(enum retro_pixel_format *)data; return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY: *(const char **)data = "lr/system"; return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char **)data = "lr/save"; return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *v = data;
        v->value = NULL;
        const char *e = getenv("LRVARS");   /* "clave=valor;clave=valor" */
        if (e && v->key) {
            const char *p = strstr(e, v->key);
            if (p && p[strlen(v->key)] == '=') {
                static char val[128];
                p += strlen(v->key) + 1;
                size_t n = strcspn(p, ";");
                if (n >= sizeof val) n = sizeof val - 1;
                memcpy(val, p, n); val[n] = 0;
                v->value = val;
            }
        }
        return v->value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool *)data = false; return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE: *(bool *)data = true; return true;
    default: return false;
    }
}
/* the last picture (with "dupe" frames the core gives none: the game draws at 20 per second): it is saved every
 * <every> frames even when that frame repeated the previous one */
static unsigned char *last_px; static unsigned last_w, last_h;
static void video(const void *data, unsigned w, unsigned h, size_t pitch) {
    if (!data || !every) return;
    if (!last_px || w * h > last_w * last_h) { free(last_px); last_px = malloc((size_t)w * h * 3); }
    last_w = w; last_h = h;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            unsigned char *px = last_px + ((size_t)y * w + x) * 3;
            const unsigned char *row = (const unsigned char *)data + y * pitch;
            if (fmt == RETRO_PIXEL_FORMAT_XRGB8888) { unsigned v = ((const unsigned *)row)[x]; px[0] = v >> 16; px[1] = v >> 8; px[2] = v; }
            else { unsigned short v = ((const unsigned short *)row)[x];
                   if (fmt == RETRO_PIXEL_FORMAT_RGB565) { px[0] = (v >> 11) << 3; px[1] = ((v >> 5) & 63) << 2; px[2] = (v & 31) << 3; }
                   else { px[0] = ((v >> 10) & 31) << 3; px[1] = ((v >> 5) & 31) << 3; px[2] = (v & 31) << 3; } }
        }
}
static void save_capture(void) {
    if (!every || frame % every || !last_px) return;
    char name[64];
    snprintf(name, sizeof name, "lr_capturas/%06u.ppm", frame);
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", last_w, last_h);
    fwrite(last_px, 3, (size_t)last_w * last_h, f);
    fclose(f);
}
static void audio(int16_t l, int16_t r) { (void)l; (void)r; }
static FILE *wavf;
static size_t audio_batch(const int16_t *d, size_t n) { if (wavf) fwrite(d, 4, n, wavf); return n; }
static void poll(void) {}
static struct { int x, y; unsigned at; } touches_[256];
static int nt;
static int16_t input(unsigned port, unsigned dev, unsigned idx, unsigned id) {
    if (port == 0 && (dev == RETRO_DEVICE_MOUSE || dev == RETRO_DEVICE_POINTER))   /* "toque:X:Y@cuadro": la pantalla de abajo */
        for (int i = 0; i < nt; i++)
            if (frame >= touches_[i].at && frame < touches_[i].at + 8) {
                if (dev == RETRO_DEVICE_MOUSE) return id == RETRO_DEVICE_ID_MOUSE_LEFT;
                if (id == RETRO_DEVICE_ID_POINTER_PRESSED) return 1;
                if (id == RETRO_DEVICE_ID_POINTER_X) return (int16_t)((40 + touches_[i].x + 0.5) / 400.0 * 65534 - 32767);
                if (id == RETRO_DEVICE_ID_POINTER_Y) return (int16_t)((240 + touches_[i].y + 0.5) / 480.0 * 65534 - 32767);
            }
    if (port > 1 || dev != RETRO_DEVICE_JOYPAD || idx) return 0;
    for (int i = 0; i < np; i++)   /* ids 0-15: mando 1; 16-31 (botón con "2" al final): mando 2 */
        if ((unsigned)presses[i].id == id + port * 16 && frame >= presses[i].at && frame < presses[i].at + 8) return 1;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "uso: lrrun NUCLEO.so JUEGO.3dsx [CUADROS] [CADA] [botones]\n"); return 1; }
    if (argc > 3) maxf = (unsigned)atoi(argv[3]);
    if (argc > 4) every = (unsigned)atoi(argv[4]);
    if (argc > 5) {
        static const struct { const char *n; int id; } b[] = { { "b", 0 }, { "y", 1 }, { "select", 2 }, { "start", 3 }, { "arriba", 4 },
            { "abajo", 5 }, { "izq", 6 }, { "der", 7 }, { "a", 8 }, { "x", 9 }, { "l", 10 }, { "r", 11 } };
        char *s = strdup(argv[5]), *save = NULL;
        for (char *t = strtok_r(s, ",", &save); t && np < 4096; t = strtok_r(NULL, ",", &save)) {
            char *at = strchr(t, '@');
            if (!at) continue;
            *at = 0;
            int tx, ty;
            if (sscanf(t, "toque:%d:%d", &tx, &ty) == 2 && nt < 256) { touches_[nt].x = tx; touches_[nt].y = ty; touches_[nt++].at = (unsigned)atoi(at + 1); continue; }
            int pad2 = 0;
            size_t tl = strlen(t);
            if (tl > 1 && t[tl - 1] == '2') { pad2 = 1; t[tl - 1] = 0; }   /* "a2": el mando 2 */
            for (size_t i = 0; i < sizeof b / sizeof b[0]; i++)
                if (!strcmp(t, b[i].n)) { presses[np].id = b[i].id + pad2 * 16; presses[np++].at = (unsigned)atoi(at + 1); }
        }
    }
    if (getenv("LRWAV")) wavf = fopen(getenv("LRWAV"), "wb");   /* audio crudo: estéreo 16 bits */
    mkdir("lr", 0777); mkdir("lr/system", 0777); mkdir("lr/save", 0777); mkdir("lr_capturas", 0777);
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { fprintf(stderr, "%s\n", dlerror()); return 1; }
#define SYM(n) __typeof__(&n) p_##n = (__typeof__(&n))dlsym(h, #n)
    SYM(retro_set_environment); SYM(retro_set_video_refresh); SYM(retro_set_audio_sample); SYM(retro_set_audio_sample_batch);
    SYM(retro_set_input_poll); SYM(retro_set_input_state); SYM(retro_init); SYM(retro_load_game); SYM(retro_run);
    p_retro_set_environment(env);
    p_retro_set_video_refresh(video);
    p_retro_set_audio_sample(audio);
    p_retro_set_audio_sample_batch(audio_batch);
    p_retro_set_input_poll(poll);
    p_retro_set_input_state(input);
    p_retro_init();
    struct retro_game_info gi = { argv[2], NULL, 0, NULL };
    if (!p_retro_load_game(&gi)) { fprintf(stderr, "no se pudo cargar %s\n", argv[2]); return 1; }
    if (getenv("LRSRAM")) {   /* LRSRAM=archivo: la memoria guardada del núcleo (en la PS1, la tarjeta 1, .mcd) */
        SYM(retro_get_memory_data); SYM(retro_get_memory_size);
        void *m = p_retro_get_memory_data ? p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
        size_t n = p_retro_get_memory_size ? p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
        FILE *f = fopen(getenv("LRSRAM"), "rb");
        if (m && f) fprintf(stderr, "tarjeta: %zu bytes\n", fread(m, 1, n, f));
        if (f) fclose(f);
    }
    for (frame = 1; frame <= maxf; frame++) { p_retro_run(); save_capture(); }
    fprintf(stderr, "fin: %u cuadros\n", maxf);
    _exit(0);
}
