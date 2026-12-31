/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 kernel core.
 */
#ifndef PICO2BSD_KERNEL_H
#define PICO2BSD_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#define PICO2BSD_OSNAME    "FreeBSD"
#define PICO2BSD_OSRELEASE "15.2-RP2350"
#define PICO2BSD_VERSION   "FreeBSD/RP2350 0.1"
#define PICO2BSD_HOSTNAME  "pico2"
#define PICO2BSD_MACHINE   "arm"

#define PICO2BSD_BOOTVER "#1: " __DATE__ " " __TIME__

void kernel_init(void);
void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void klog_init(void);
void klog_dump(void);
const char *kernel_version_string(void);
uint32_t kernel_uptime_ms(void);
void kernel_reboot(void) __attribute__((noreturn));
const char *kernel_hostname(void);
void kernel_set_hostname(const char *name);

#endif
