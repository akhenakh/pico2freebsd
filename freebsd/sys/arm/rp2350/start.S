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
	.word fault_handler		/* NMI */
	.word fault_handler		/* HardFault */
	.word fault_handler		/* MemManage */
	.word fault_handler		/* BusFault */
	.word fault_handler		/* UsageFault */
	.word 0, 0, 0, 0		/* reserved */
	.word SVC_Handler		/* SVCall */
	.word fault_handler		/* DebugMon */
	.word 0
	.word pendsv_handler		/* PendSV */
	.word systick_handler		/* SysTick */
	.rept 14
	.word fault_handler	/* IRQ 0..13 */
	.endr
	.word usbctrl_irq_handler	/* IRQ 14: USBCTRL_IRQ */
	.rept 49
	.word fault_handler	/* IRQ 15..63 */
	.endr

	.section .text
	.thumb_func
	.global fault_handler
fault_handler:
	mrs	r0, msp
	bl	rp_fault_report
	b	fault_handler

	.thumb_func
	.global reset
reset:
	ldr	r0, =__stack_top
	msr	msp, r0
	/* Copy initialized .data from its flash load image into SRAM. */
	ldr	r0, =__data_start
	ldr	r1, =__data_end
	ldr	r2, =__data_load_start
1:	cmp	r0, r1
	bhs	2f
	ldr	r3, [r2], #4
	str	r3, [r0], #4
	b	1b
2:	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	movs	r2, #0
3:	cmp	r0, r1
	bhs	4f
	str	r2, [r0], #4
	b	3b
4:	bl	rp2350_console_init
	bl	rp2350_sched_early_init
	cpsie	i
	bl	mi_startup
3:	b	3b
