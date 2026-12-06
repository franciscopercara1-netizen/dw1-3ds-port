@ port_call_on_stack(fn, stack_top): llama a fn con la pila en stack_top y vuelve a la pila original.
@ port_resume(regs): sigue la ejecución con los registros de un CpuRegisters (después de una excepción).
	.arm
	.global port_call_on_stack
	.type port_call_on_stack, %function
port_call_on_stack:
	push {r4, lr}
	mov r4, sp
	mov sp, r1
	blx r0
	mov sp, r4
	pop {r4, pc}

	.global port_resume
	.type port_resume, %function
port_resume:
	ldr r1, [r0, #64]       @ cpsr: sólo las banderas
	msr cpsr_f, r1
	ldr sp, [r0, #52]
	ldr lr, [r0, #56]
	ldr r1, [r0, #60]       @ pc: se deja debajo de la pila de destino y se salta con pop
	str r1, [sp, #-4]!
	ldm r0, {r0-r12}
	pop {pc}
