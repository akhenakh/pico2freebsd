/* FreeBSD ARM EABI syscall stub: r7 = syscall, r0-r5 args, svc #0. */
	.syntax unified
	.thumb
	.text
	.align 2
	.global user_syscall
	.type user_syscall, %function
	.thumb_func
user_syscall:
	push	{r4-r8, lr}
	mov	r4, r0			/* syscall number */
	ldr	r5, [sp, #24]		/* fifth argument (a4) */
	mov	r7, r4
	mov	r0, r1
	mov	r1, r2
	mov	r2, r3
	mov	r3, r5
	svc	#0
	it	cs
	rsbcs	r0, r0, #0		/* carry => -errno */
	pop	{r4-r8, pc}
	.size user_syscall, .-user_syscall
