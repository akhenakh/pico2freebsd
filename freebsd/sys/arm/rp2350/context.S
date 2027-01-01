/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Cooperative Cortex-M33 context switch for the FreeBSD ULE scheduler.
 *   void rp2350_switch(uint32_t **oldsp, uint32_t *newsp);
 *   void rp2350_throw(uint32_t *newsp) __dead2;
 */
	.syntax unified
	.thumb
	.text
	.align 2

	.global rp2350_switch
	.type rp2350_switch, %function
rp2350_switch:
	push	{r4-r11, lr}
	str	sp, [r0]
	mov	sp, r1
	pop	{r4-r11, pc}
	.size rp2350_switch, .-rp2350_switch

	.global rp2350_throw
	.type rp2350_throw, %function
rp2350_throw:
	mov	sp, r0
	pop	{r4-r11, pc}
	.size rp2350_throw, .-rp2350_throw

/* Resume a forked user thread from its saved SVC register frame by building
 * a Thread-mode exception frame and performing an EXC_RETURN.  This is
 * required because fork is invoked from the SVC handler (Handler mode);
 * jumping straight to userland would leave the CPU with IPSR=SVC active.
 * r4 points to struct rp_fork_resume (see vfs.c). */
	.global rp2350_fork_resume
	.type rp2350_fork_resume, %function
	.thumb_func
rp2350_fork_resume:
	mov	r12, r4
	ldr	r0, [r12, #0]		/* translated user SP */
	bic	r0, r0, #7		/* align frame base to 8 bytes */
	subs	r0, r0, #32		/* fake hardware frame below user SP */
	mov	sp, r0
	ldr	r3, [r12, #32]		/* saved xPSR */
	str	r3, [sp, #28]
	ldr	r3, [r12, #28]		/* saved PC after SVC */
	str	r3, [sp, #24]
	ldr	r3, [r12, #24]		/* saved user LR */
	str	r3, [sp, #20]
	ldr	r3, [r12, #20]		/* saved r12 */
	str	r3, [sp, #16]
	ldr	r3, [r12, #16]		/* saved r3 */
	str	r3, [sp, #12]
	ldr	r3, [r12, #12]		/* saved r2 */
	str	r3, [sp, #8]
	ldr	r3, [r12, #8]		/* saved r1 */
	str	r3, [sp, #4]
	movs	r3, #0			/* fork returns 0 in the child */
	str	r3, [sp, #0]
	ldr	r5, [r12, #40]
	ldr	r6, [r12, #44]
	ldr	r7, [r12, #48]
	ldr	r8, [r12, #52]
	ldr	r9, [r12, #56]
	ldr	r10, [r12, #60]
	ldr	r11, [r12, #64]
	ldr	r4, [r12, #36]
	cpsie	i
	ldr	lr, =0xfffffff9		/* EXC_RETURN: Thread mode, MSP */
	bx	lr
	.ltorg
	.size rp2350_fork_resume, .-rp2350_fork_resume

/* Resume a forked unprivileged user thread on its PSP stack.  The handler
 * builds a PSP exception frame and returns via EXC_RETURN 0xfffffffd. */
	.global rp2350_fork_resume_psp
	.type rp2350_fork_resume_psp, %function
	.thumb_func
rp2350_fork_resume_psp:
	mov	r12, r4
	ldr	r0, [r12, #0]		/* translated user SP */
	bic	r0, r0, #7
	subs	r0, r0, #32
	msr	psp, r0
	mov	r2, r0
	ldr	r3, [r12, #32]
	str	r3, [r2, #28]
	ldr	r3, [r12, #28]		/* PC */
	str	r3, [r2, #24]
	ldr	r3, [r12, #24]		/* user LR */
	str	r3, [r2, #20]
	ldr	r3, [r12, #20]		/* r12 */
	str	r3, [r2, #16]
	ldr	r3, [r12, #16]		/* r3 */
	str	r3, [r2, #12]
	ldr	r3, [r12, #12]		/* r2 */
	str	r3, [r2, #8]
	ldr	r3, [r12, #8]		/* r1 */
	str	r3, [r2, #4]
	movs	r3, #0			/* fork returns 0 in child */
	str	r3, [r2, #0]
	ldr	r5, [r12, #40]
	ldr	r6, [r12, #44]
	ldr	r7, [r12, #48]
	ldr	r8, [r12, #52]
	ldr	r9, [r12, #56]
	ldr	r10, [r12, #60]
	ldr	r11, [r12, #64]
	ldr	r4, [r12, #36]
	cpsie	i
	ldr	lr, =0xfffffffd		/* EXC_RETURN: Thread mode, PSP */
	bx	lr
	.ltorg
	.size rp2350_fork_resume_psp, .-rp2350_fork_resume_psp

/* Enter unprivileged userland on a dedicated PSP stack.  r0=entry, r1=top.
 * This tiny trampoline lives in a dedicated 32-byte MPU region so the
 * instruction fetch after dropping privilege is still mapped. */
	.section .mpu_tramp, "ax"
	.balign 32
	.global rp_user_enter
	.type rp_user_enter, %function
	.thumb_func
rp_user_enter:
	msr	psp, r1
	isb
	cpsie	i
	movs	r2, #3			/* CONTROL.nPRIV | SPSEL */
	msr	control, r2
	isb
	bx	r0
	.size rp_user_enter, .-rp_user_enter
	.space	32 - (. - rp_user_enter)
	.text

/* Cortex-M33 SVCall: save r4-r11, pass a pointer to the saved register
 * frame to the C syscall dispatcher, then exception-return. */
	.global SVC_Handler
	.type SVC_Handler, %function
	.thumb_func
SVC_Handler:
	push	{r4-r11, lr}		/* kernel stack (MSP) */
	mov	r0, sp			/* saved r4-r11, lr */
	mrs	r1, psp			/* user hardware frame */
	bl	rp_svc_dispatch
	pop	{r4-r11, lr}
	cpsie	i
	bx	lr
	.size SVC_Handler, .-SVC_Handler

/* Cortex-M33 SysTick hardware tick and PendSV reschedule hook. */
	.global systick_handler
	.type systick_handler, %function
	.thumb_func
systick_handler:
	push	{lr}
	bl	rp2350_systick_isr
	pop	{pc}
	.size systick_handler, .-systick_handler

	.global pendsv_handler
	.type pendsv_handler, %function
	.thumb_func
pendsv_handler:
	push	{r4-r11, lr}
	mov	r0, sp			/* saved r4-r11, EXC_RETURN */
	mrs	r1, psp
	bl	rp2350_pendsv_preempt
	pop	{r4-r11, lr}
	cpsie	i
	bx	lr
	.size pendsv_handler, .-pendsv_handler

/* RP2350 USBCTRL_IRQ (NVIC IRQ 14): service setup/buffer events promptly so
 * the host sees a responsive device even while a kernel thread busy-waits. */
	.global usbctrl_irq_handler
	.type usbctrl_irq_handler, %function
	.thumb_func
usbctrl_irq_handler:
	push	{r4, lr}
	bl	rp_usb_cdc_irq
	pop	{r4, pc}
	.size usbctrl_irq_handler, .-usbctrl_irq_handler
