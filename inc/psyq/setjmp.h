/*
 * $PSLibId: Run-time Library Release 4.3$
 */
/*
 * File:setjmp.h
 * simple non-local-jump for single task environment
 */

#ifndef _SETJMP_H
#define _SETJMP_H

/* jmp_buf indices */
#define	JB_PC		0
#define	JB_SP		1
#define	JB_FP		2
#define	JB_S0		3
#define	JB_S1		4
#define	JB_S2		5
#define	JB_S3		6
#define	JB_S4		7
#define	JB_S5		8
#define	JB_S6		9
#define	JB_S7		10
#define	JB_GP		11

/* port: room for the ARM/x86 setjmp of newlib/glibc (the PS1 kept 12 registers) */
#define	JB_SIZE		64

#if defined(_LANGUAGE_C)||defined(LANGUAGE_C)||defined(_LANGUAGE_C_PLUS_PLUS)||defined(__cplusplus)||defined(c_plusplus)
typedef int jmp_buf[JB_SIZE] __attribute__((aligned(8)));
#if defined(_LANGUAGE_C_PLUS_PLUS)||defined(__cplusplus)||defined(c_plusplus)
extern "C" {
#endif
/* port: with -fno-builtin GCC no longer knows that setjmp returns twice; without this, -O2 keeps values in registers
 * across it and the script interpreter breaks (black screen after naming the player) */
extern int setjmp(jmp_buf) __attribute__((returns_twice));
extern void longjmp(jmp_buf, int) __attribute__((noreturn));
#if defined(_LANGUAGE_C_PLUS_PLUS)||defined(__cplusplus)||defined(c_plusplus)
}
#endif
#endif

#endif /* _SETJMP_H */
