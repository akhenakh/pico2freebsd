/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 kernel core: boot banner, kernel log ring, identity.
 */
#include "kernel.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "hardware/watchdog.h"

#include "platform.h"

#define KLOG_SIZE 4096

static char klog_ring[KLOG_SIZE];
static size_t klog_head;
static size_t klog_used;
static char k_hostname[64] = PICO2BSD_HOSTNAME;
static char k_version[160];

static void klog_ring_put(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		klog_ring[klog_head] = s[i];
		klog_head = (klog_head + 1) % KLOG_SIZE;
		if (klog_used < KLOG_SIZE)
			klog_used++;
	}
}

void klog_init(void)
{
	klog_head = 0;
	klog_used = 0;
	snprintf(k_version, sizeof(k_version),
	    "%s %s %s %s", PICO2BSD_OSNAME, PICO2BSD_OSRELEASE,
	    PICO2BSD_BOOTVER, PICO2BSD_MACHINE);
}

void klog(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof(buf))
		n = sizeof(buf) - 1;
	/* Always terminate with a newline for the kernel log. */
	if (n == 0 || buf[n - 1] != '\n') {
		if ((size_t)n + 1 < sizeof(buf)) {
			buf[n++] = '\n';
			buf[n] = '\0';
		}
	}
	fputs(buf, stdout);
	fflush(stdout);
	klog_ring_put(buf, (size_t)n);
}

void klog_dump(void)
{
	size_t start = (klog_head + KLOG_SIZE - klog_used) % KLOG_SIZE;

	for (size_t i = 0; i < klog_used; i++) {
		char c = klog_ring[(start + i) % KLOG_SIZE];
		putchar(c);
	}
	fflush(stdout);
}

const char *kernel_version_string(void)
{
	return k_version;
}

uint32_t kernel_uptime_ms(void)
{
	return to_ms_since_boot(get_absolute_time());
}

const char *kernel_hostname(void)
{
	return k_hostname;
}

void kernel_set_hostname(const char *name)
{
	if (name != NULL && name[0] != '\0') {
		strncpy(k_hostname, name, sizeof(k_hostname) - 1);
		k_hostname[sizeof(k_hostname) - 1] = '\0';
	}
}

void kernel_reboot(void)
{
	printf("\nrebooting...\n");
	fflush(stdout);
	platform_reset();
}

static void board_serial(char *out, size_t outlen)
{
	pico_unique_board_id_t id;
	char hex[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
	static const char digits[] = "0123456789abcdef";

	pico_get_unique_board_id(&id);
	for (size_t i = 0; i < PICO_UNIQUE_BOARD_ID_SIZE_BYTES; i++) {
		hex[i * 2] = digits[(id.id[i] >> 4) & 0xf];
		hex[i * 2 + 1] = digits[id.id[i] & 0xf];
	}
	hex[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2] = '\0';
	strncpy(out, hex, outlen - 1);
	out[outlen - 1] = '\0';
}

void kernel_init(void)
{
	char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];

	klog_init();
	board_serial(serial, sizeof(serial));

	klog("");
	klog("%s", PICO2BSD_VERSION);
	klog("Copyright (c) 1992-2025 The FreeBSD Project.");
	klog("Copyright (c) 2026 Pico2BSD contributors.");
	klog("");
	klog("FreeBSD %s %s", PICO2BSD_OSRELEASE, PICO2BSD_BOOTVER);
	klog("CPU: %s (150.00-MHz, 2 cores)", platform_cpu_name());
	klog("real memory = %u KiB, flash = %u MiB, no MMU (MPU only)",
	    (unsigned)(platform_physmem() / 1024),
	    (unsigned)(platform_flash_size() / (1024u * 1024u)));
	klog("pico2bsd: FreeBSD libkern (15.2) + lwIP 2.2.1 + CYW43439");
	klog("pico2bsd: board serial %s", serial);
	klog("kernel: boot complete, entering shell");
}
