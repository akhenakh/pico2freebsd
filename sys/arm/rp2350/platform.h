/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 machine-dependent platform interface for FreeBSD/RP2350.
 */
#ifndef PICO2BSD_PLATFORM_H
#define PICO2BSD_PLATFORM_H

#include <stdint.h>

void platform_init(void);
const char *platform_cpu_name(void);
const char *platform_board_name(void);
uint32_t platform_physmem(void);
uint32_t platform_flash_size(void);
void platform_reset(void) __attribute__((noreturn));

#endif
