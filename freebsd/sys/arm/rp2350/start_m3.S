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

/* Cortex-M33 SVCall: save r4-r11, pass a pointer to the saved register
 * frame to the C syscall dispatcher, then exception-return. */
	.global SVC_Handler
	.type SVC_Handler, %function
	.thumb_func
SVC_Handler:
	push	{r4-r11, lr}
	sub	sp, sp, #4
	add	r0, sp, #4
	bl	rp_svc_dispatch
	add	sp, sp, #4
	pop	{r4-r11, lr}
	bx	lr
	.size SVC_Handler, .-SVC_Handler

/* M7c: Cortex-M33 SysTick hardware tick and PendSV reschedule hook. */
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
	push	{lr}
	bl	rp2350_pendsv_isr
	pop	{pc}
	.size pendsv_handler, .-pendsv_handler
