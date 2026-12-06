/* Las macros de la GTE (el coprocesador 3D de la PS1) que el juego usa, como llamadas al GTE en C del port
 * (shim/psyq/gte.c). En la PS1 son instrucciones del coprocesador escritas en ensamblador MIPS. */
#ifndef PORT_INLINE_N_H
#define PORT_INLINE_N_H
#include "port_gte.h"

#define gte_ldv0(v)              port_gte_ldv0((const void *)(v))
#define gte_ldv3(v0, v1, v2)     port_gte_ldv3((const void *)(v0), (const void *)(v1), (const void *)(v2))
#define gte_rtps()               port_gte_rtps()
#define gte_rtpt()               port_gte_rtpt()
#define gte_stsxy(p)             port_gte_stsxy((void *)(p))
#define gte_stsxy3(p0, p1, p2)   port_gte_stsxy3((void *)(p0), (void *)(p1), (void *)(p2))
#define gte_stszotz(p)           port_gte_stszotz((void *)(p))
#define gte_ldlzc(v)             port_gte_ldlzc((int)(v))
#define gte_stlzc(p)             port_gte_stlzc((void *)(p))
#define gte_SetRotMatrix(m)      SetRotMatrix((MATRIX *)(m))
#define gte_SetTransMatrix(m)    SetTransMatrix((MATRIX *)(m))
#endif
