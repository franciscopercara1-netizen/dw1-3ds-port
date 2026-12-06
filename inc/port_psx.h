/* incluido antes de cada archivo del juego */
extern unsigned char port_lowram[];   /* la memoria baja de la PS1 (0x80000000-0x8008FFFF), ver tools_patch_src.py */
void port_overlay_loaded(int ovl);   /* shim/psyq/overlay.c */
extern int port_esp;                  /* 1: disco con el parche al español (shim/psyq/esp.c) */
void *port_ps1(unsigned addr);         /* el lugar en el port de una dirección del programa principal de la PS1 */
#define ESP(jp, es) (port_esp ? (es) : (jp))
#define ESP_PS1(sym, addr) (port_esp ? (__typeof__(&(sym)[0]))port_ps1(addr) : &(sym)[0])
#define ESP_ITEMS ESP_PS1(ITEM_PARA, 0x8015fb64)   /* la tabla de objetos del parche (en el búfer de guiones) */
extern int port_test_battle;   /* ui/prueba.c: modo prueba de combate */
