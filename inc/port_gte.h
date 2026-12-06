/* El GTE del port: los registros y las operaciones que usa el juego (implementación en shim/psyq/gte.c). */
#ifndef PORT_GTE_H
#define PORT_GTE_H
void port_gte_ldv0(const void *v);
void port_gte_ldv3(const void *v0, const void *v1, const void *v2);
void port_gte_rtps(void);
void port_gte_rtpt(void);
void port_gte_stsxy(void *p);
void port_gte_stsxy3(void *p0, void *p1, void *p2);
void port_gte_stszotz(void *p);
void port_gte_ldlzc(int v);
void port_gte_stlzc(void *p);
#endif
