/* El pegamento entre libgpu (shim/psyq) y la GPU emulada de pcsx_rearmed (gpulib + el dibujante Unai, en pr/).
 * gpulib recibe los comandos de la GPU de la PS1 y dibuja en su VRAM (1024x512, 16 bits). La salida de video la
 * hace el sistema (rt/ o host/) leyendo esa VRAM con port_gpu_vram(): acá la salida de gpulib (vout) no hace nada. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "gpu.h"
#include "plugin_lib.h"

void port_log(const char *fmt, ...);

/* direct access (PC harness, and the 3DS before its drawing thread starts) */
/* single words (a command sent word by word, like LoadImage's header) go to gpulib's command buffer, which keeps
 * incomplete commands; GPUwriteDataMem would drop them */
void port_gpu_direct_gp0(const uint32_t *w, int n) { if (n == 1) GPUwriteData(*w); else GPUwriteDataMem((uint32_t *)w, n); }
void port_gpu_direct_gp1(uint32_t w) { GPUwriteStatus(w); }
void port_gpu_direct_read(uint32_t *w, int n) { GPUreadDataMem(w, n); }
#ifndef PORT_GPU_THREAD
void port_gp0_mem(const uint32_t *w, int n) {
    port_gpu_direct_gp0(w, n);
}
void port_gp1(uint32_t w) { GPUwriteStatus(w); }
void port_gpu_read(uint32_t *w, int n) { GPUreadDataMem(w, n); }
void port_gpu_sync(void) {}
#endif

static unsigned int frame_count, hcnt;
static struct rearmed_cbs cbs;

void port_gpu_init(void) {
    static int done;
    if (done) return;
    done = 1;
    memset(&cbs, 0, sizeof cbs);
    cbs.gpu_frame_count = &frame_count;
    cbs.gpu_hcnt = &hcnt;
    cbs.gpu_unai.lighting = 1;   /* color modulation of textures (the PS1's lighting) */
    cbs.gpu_unai.blending = 1;   /* semi-transparency */
    GPUinit();                   /* (its renderer_init resets Unai's options: they go after) */
    GPUrearmedCallbacks(&cbs);
}
const uint16_t *port_gpu_vram(void) { return gpu.vram; }
uint16_t *port_gpu_vram_rw(void) { return gpu.vram; }
uint32_t port_gpu_status(void) { return gpu.status; }

int vout_init(void) { return 0; }
int vout_finish(void) { return 0; }
int vout_update(struct psx_gpu *g, int src_x, int src_y) { (void)g; (void)src_x; (void)src_y; return 0; }
void vout_blank(struct psx_gpu *g) { (void)g; }
void vout_set_config(const struct rearmed_cbs *c) { (void)c; }

void SysPrintf(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    port_log("%s", buf);
}
