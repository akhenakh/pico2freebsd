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
