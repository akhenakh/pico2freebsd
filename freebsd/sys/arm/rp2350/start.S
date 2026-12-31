/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Cortex-M33 reset vector and entry for the FreeBSD/RP2350 kernel.
 */
	.syntax unified
	.thumb

	.section .vectors, "a"
	.word __stack_top
	.word reset
	.space 0x100

	.section .text
	.thumb_func
	.global reset
reset:
	ldr	r0, =__stack_top
	msr	msp, r0
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	movs	r2, #0
1:	cmp	r0, r1
	bhs	2f
	str	r2, [r0], #4
	b	1b
2:	bl	rp2350_console_init
	bl	rp2350_m3_early_init
	bl	mi_startup
3:	b	3b
