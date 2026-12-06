/* La memoria y la biblioteca C de la PS1 que el juego espera, en el port.
 *
 * - El scratchpad (1 KB de memoria rápida de la PS1 en 0x1F800000) es un arreglo común.
 * - El montón (heap) de la PS1: el juego lo arma con InitHeap3 entre _end y la pila (main.c initializeHeap). Acá
 *   _end y la pila apuntan a un arreglo estático, para que todo lo que el juego reserva quede debajo de los 16 MB,
 *   como piden las listas de dibujo de la GPU (direcciones de 24 bits).
 * - malloc3/free3: el mismo algoritmo simple de la PsyQ (primer hueco que alcanza, bloques con encabezado).
 * - rand: el generador de la PS1 (los combates y los eventos dependen de la secuencia exacta).
 */
#include <stdint.h>
#include <string.h>
#include "port.h"

u_long port_scratchpad[256];

/* el montón de la PS1: unos 1,4 MB en la consola; algo más acá */
#define HEAP_BYTES (2u << 20)
static uint8_t port_heap[HEAP_BYTES] __attribute__((aligned(16)));
unsigned long port_end, port_stack_addr, port_stack_size;

void port_sys_init(void) {
    port_end = (unsigned long)(uintptr_t)port_heap;
    port_stack_size = 0;                                   /* en KB, como el _stack_size del enlazador */
    port_stack_addr = port_end + HEAP_BYTES;
    port_esp_init();          /* antes de la copia de los overlays: los textos en español van en ella */
    port_overlay_snapshot();
}

/* ---- malloc3 / free3 (libapi): bloques [tamaño | libre] seguidos de los datos ---- */
typedef struct HeapBlock { uint32_t size; uint32_t used; } HeapBlock;   /* size incluye el encabezado */
static uint8_t *heap_lo, *heap_hi;

void InitHeap3(unsigned long *head, unsigned long size) {
    heap_lo = (uint8_t *)head;
    heap_hi = heap_lo + (size & ~7u);
    HeapBlock *b = (HeapBlock *)heap_lo;
    b->size = (uint32_t)(heap_hi - heap_lo);
    b->used = 0;
}

void *malloc3(size_t n) {
    if (!heap_lo || n == 0) return NULL;
    uint32_t need = (uint32_t)((n + 7) & ~7u) + sizeof(HeapBlock);
    for (uint8_t *p = heap_lo; p < heap_hi; p += ((HeapBlock *)p)->size) {
        HeapBlock *b = (HeapBlock *)p;
        if (b->used) continue;
        /* juntar los libres que siguen */
        while (p + b->size < heap_hi && !((HeapBlock *)(p + b->size))->used)
            b->size += ((HeapBlock *)(p + b->size))->size;
        if (b->size < need) continue;
        if (b->size - need >= sizeof(HeapBlock) + 8) {
            HeapBlock *rest = (HeapBlock *)(p + need);
            rest->size = b->size - need;
            rest->used = 0;
            b->size = need;
        }
        b->used = 1;
        return p + sizeof(HeapBlock);
    }
    port_log("malloc3: sin memoria para %u bytes\n", (unsigned)n);
    return NULL;
}

void free3(void *ptr) {
    if (!ptr) return;
    HeapBlock *b = (HeapBlock *)((uint8_t *)ptr - sizeof(HeapBlock));
    if ((uint8_t *)b < heap_lo || (uint8_t *)b >= heap_hi) return;
    b->used = 0;
}

/* ---- C de la PS1 ---- */
static uint32_t rand_seed = 0x24040001;   /* el valor inicial de la BIOS */
int rand(void) {
    rand_seed = rand_seed * 0x41C64E6D + 12345;
    return (int)((rand_seed >> 16) & 0x7FFF);
}
void srand(unsigned int seed) { rand_seed = seed; }

void bzero(void *p, size_t n) { if ((int)n > 0) memset(p, 0, n); }


/* la memoria baja de la PS1 (0x80000000-0x8008FFFF, debajo del programa principal). El juego guarda ahí búferes y
 * carga ahí los archivos de los overlays (BTL_REL.BIN en 0x80052AE0...): su código ya está en el programa, pero el
 * juego lee datos de esos archivos por dirección (por ejemplo el TIM de la definitiva). */
unsigned char port_lowram[0x90000] __attribute__((aligned(64)));
