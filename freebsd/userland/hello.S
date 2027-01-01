/* Tiny ELF32 Thumb program installed as /bin/hello and loaded by execve.
 * On entry: r0=argc, r1=argv, r2=envp (port's flat exec ABI). */
	.syntax unified
	.thumb
	.text
	.align 2
	.global _start
	.thumb_func
_start:
	push	{r4-r6, lr}
	mov	r4, r0
	mov	r5, r1
	mov	r6, r2
	movs	r0, #1
	adr	r1, msg
	movs	r2, #43
	movs	r7, #4
	svc	#0
	cmp	r4, #1
	ble	1f
	cmp	r5, #0
	beq	1f
	ldr	r0, [r5, #4]
	cmp	r0, #0
	beq	1f
	adr	r1, argmsg
	movs	r2, #7
	movs	r0, #1
	movs	r7, #4
	svc	#0
	ldr	r0, [r5, #4]
	bl	write_cstr
	adr	r1, nl
	movs	r2, #1
	movs	r0, #1
	movs	r7, #4
	svc	#0
1:
	cmp	r6, #0
	beq	2f
	ldr	r0, [r6, #0]
	cmp	r0, #0
	beq	2f
	adr	r1, envmsg
	movs	r2, #7
	movs	r0, #1
	movs	r7, #4
	svc	#0
	ldr	r0, [r6, #0]
	bl	write_cstr
	adr	r1, nl
	movs	r2, #1
	movs	r0, #1
	movs	r7, #4
	svc	#0
2:
	movs	r0, #0
	movs	r7, #1
	svc	#0
3:	b	3b

	.thumb_func
write_cstr:
	mov	r3, r0
	movs	r2, #0
4:	ldrb	r0, [r3, r2]
	cmp	r0, #0
	beq	5f
	adds	r2, #1
	b	4b
5:	movs	r0, #1
	mov	r1, r3
	movs	r7, #4
	svc	#0
	bx	lr

	.align 2
msg:
	.ascii "userland: hello from /bin/hello via execve\n"
argmsg:
	.ascii "argv1: "
envmsg:
	.ascii "envp0: "
nl:
	.ascii "\n"
