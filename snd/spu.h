/* El chip de sonido de la PS1 en software (snd/spu.c). */
#ifndef SPU_H
#define SPU_H
#include <stdint.h>

#define SPU_RAM_SIZE (512 * 1024)
#define SPU_VOICES 24
#define SPU_RATE 44100

enum { ENV_OFF, ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE };

typedef struct {
    uint32_t start, addr, repeat;   /* bytes in spu_ram */
    uint32_t pos, pitch;            /* 4.12: position in the block (28 samples), step per output sample */
    int16_t buf[28], prev;
    int old, older;
    uint8_t flags;
    uint16_t adsr1, adsr2;
    int level, phase, e_inc, e_exp, e_cycles, e_step, e_count;
    int vol_l, vol_r;               /* 0..0x4000 */
    int on, keyed;
    int reverb;                     /* this voice feeds the reverb (the tone's mode bit 2) */
    uint32_t age;                   /* samples since key on (to steal the oldest) */
    /* libsnd's bookkeeping */
    int seq, chan, note, vab, prog, tone;
} SpuVoice;

extern uint8_t spu_ram[SPU_RAM_SIZE];
extern SpuVoice spu_voices[SPU_VOICES];

void spu_key_on(int n);
void spu_key_off(int n);
int spu_status(int n);
void spu_reverb(int on, int depth_l, int depth_r);
void spu_mix(int16_t *out, int frames, int master_l, int master_r);
#endif
