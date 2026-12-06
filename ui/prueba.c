#include <stdlib.h>
/* Modo de prueba de combate (para medir el rendimiento con combates largos y llenos).
 * Se activa manteniendo SELECT al arrancar o con el archivo sdmc:/3ds/dw1/prueba_combate.txt (port_test_battle).
 * En cada combate: el compañero queda con 9999 de vida y de MP y 999 en sus estadísticas, los enemigos con 9999 de
 * vida, y todos los enemigos salvajes que estén en pantalla entran a la pelea (hasta 3; btl.c, tools_patch_src.py).
 * La barra del ataque final (FINISH!!) del compañero empieza llena, para probar ese ataque y su cartel.
 * Manteniendo L y R un segundo en el campo empieza un combate con los Digimon salvajes del mapa (sin buscarlos).
 * Al terminar el combate el compañero vuelve exactamente a como estaba: la partida guardada no cambia.
 * Se compila con el juego (accede a sus variables); test_battle_tick lo llama el sistema en cada refresco. */
#include <dw/entity.h>
#include <dw/params.h>
#include <dw/combat.h>
#include <stdint.h>

void port_log(const char *fmt, ...);

extern int8_t GAME_STATE;
int port_test_battle;

static int active, ticks;
static Stats saved;

int8_t startBattle(int16_t instanceId);
int port_test_force_battle;   /* (arnés de PC: BATALLA=cuadro fuerza un combate con el primer Digimon del mapa) */
uint16_t port_pad_buttons(void);

void changeMap(int16_t mapId, int16_t exitId);
int port_test_warp_map = -1, port_test_warp_exit;   /* (pruebas) cambiar de mapa apenas se pueda */
int port_test_warp_pending = -1;                    /* el primer L+R va a este mapa en vez de empezar un combate */
void test_battle_tick(void) {
    static int lr_held;
    if (port_test_warp_map >= 0 && GAME_STATE == 0) { int m = port_test_warp_map; port_test_warp_map = -1; changeMap((int16_t)m, (int16_t)port_test_warp_exit); return; }
    if (!port_test_battle) return;
    if ((port_pad_buttons() & 0x0C) == 0x0C) {
        if (++lr_held == 60 && GAME_STATE == 0) {
            if (port_test_warp_pending >= 0) { port_test_warp_map = port_test_warp_pending; port_test_warp_pending = -1; }
            else port_test_force_battle = 1;
        }
    }
    else lr_held = 0;
    if (port_test_force_battle && GAME_STATE == 0) {
        for (int i = 2; i < 10; i++)
            if (ENTITY_TABLE[i] && ENTITY_TABLE[i]->isOnMap) { port_test_force_battle = 0; startBattle(i); return; }
    }
    int battle = GAME_STATE == 1 && COMBAT_DATA_PTR;
    DigimonEntity *p = &PARTNER_ENTITY.digimonEntity;
    if (battle && !active) {
        active = 1;
        saved = p->stats;
        p->stats.base.hp = p->stats.base.mp = 9999;
        p->stats.current.currentHP = p->stats.current.currentMP = 9999;
        p->stats.base.off = p->stats.base.def = p->stats.base.speed = p->stats.base.brain = 999;
        int n = 0;
        for (int i = 1; i < 4; i++) {
            int id = COMBAT_DATA_PTR->player.entityIds[i];
            if (id < 2 || id >= 10 || !ENTITY_TABLE[id]) continue;
            DigimonEntity *e = (DigimonEntity *)ENTITY_TABLE[id];
            e->stats.base.hp = e->stats.current.currentHP = 9999;
            n++;
        }
        port_log("prueba de combate: %d enemigos\n", n);
        ticks = 0;
    } else if (battle && active) {
        /* the finisher bar, once, when the battle has set its goal */
        if (++ticks == 60 && COMBAT_DATA_PTR->fighter[0].finisherGoal > 0)
            COMBAT_DATA_PTR->fighter[0].finisherProgress = COMBAT_DATA_PTR->fighter[0].finisherGoal;
    } else if (!battle && active) {
        active = 0;
        p->stats = saved;
    }
}

/* (PC) EFETRACE=desde,hasta: los códigos de los guiones de efectos de esos cuadros */
int port_efe_trace(void) {
#ifdef PORT_HOST_TRACE
    extern char *getenv(const char *); extern volatile unsigned port_vsync_count;
    static long a = -2, b; if (a == -2) { const char *e = getenv("EFETRACE"); a = -1; if (e) { char *q; a = strtol(e, &q, 10); b = strtol(q + 1, 0, 10); } }
    return a >= 0 && (long)port_vsync_count >= a && (long)port_vsync_count <= b;
#else
    return 0;
#endif
}
