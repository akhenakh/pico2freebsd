/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 machine-dependent platform layer. The Pico SDK runtime brings up the
 * clocks, XOSC and boot stage 2 before main(); this layer exposes the board
 * identity and reset path to the machine-independent kernel.
 */
#include "platform.h"

#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#ifdef PICO_FLASH_SIZE_BYTES
#undef PICO_FLASH_SIZE_BYTES
#endif

#define PICO2BSD_FLASH_BYTES (4u * 1024u * 1024u)

void platform_init(void)
{
}

const char *platform_cpu_name(void)
{
	return "RP2350A ARM Cortex-M33 r0p4";
}

const char *platform_board_name(void)
{
	return "Raspberry Pi Pico 2 W (RP2350A)";
}

uint32_t platform_physmem(void)
{
	return 520u * 1024u;
}

uint32_t platform_flash_size(void)
{
	return PICO2BSD_FLASH_BYTES;
}

void platform_reset(void)
{
	watchdog_reboot(0, 0, 0);
	__builtin_unreachable();
}
