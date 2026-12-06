/* Lo común del port entre las bibliotecas PsyQ reescritas (shim/psyq) y el sistema (rt/ en la 3DS, host/ en PC). */
#ifndef PORT_H
#define PORT_H
#include <stdint.h>
#include <stddef.h>

typedef unsigned long u_long;
typedef unsigned short u_short;
typedef unsigned char u_char;

/* sistema (rt/ o host/) */
void port_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void port_exit(int code) __attribute__((noreturn));
int port_disc_read(uint32_t lba, uint32_t count, void *buf);   /* sectores de 2048 bytes del disco; 1 bien */
uint32_t port_disc_sectors(void);
int port_disc_read_raw(uint32_t lba, void *buf2352);   /* a whole raw sector (2352); 0 if the image has only 2048 */
void port_vsync(void);              /* un refresco de pantalla (60 por segundo): presentar, esperar, leer botones */
uint16_t port_pad_buttons(void);    /* los botones de la PS1 apretados (1 = apretado, bits del mando PS1) */
extern volatile uint32_t port_vsync_count;
const char *port_save_dir(void);  /* la carpeta de las partidas (tarjeta de memoria) */

/* shim */
void port_sys_init(void);
void port_overlay_snapshot(void);
void port_esp_init(void);
void port_gpu_init(void);
const uint16_t *port_gpu_vram(void);   /* la VRAM de la PS1 (1024x512) al día */
void port_gpu_display(int *x, int *y, int *w, int *h, int *rgb24, int *enabled);
#endif
