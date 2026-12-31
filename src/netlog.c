/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "netlog.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "pico/stdlib.h"

#define NETLOG_SIZE 8192

static char ring[NETLOG_SIZE];
static volatile int head;
static volatile int used;

static void ring_put(const char *s, int n)
{
	for (int i = 0; i < n; i++) {
		ring[head] = s[i];
		head = (head + 1) % NETLOG_SIZE;
		if (used < NETLOG_SIZE)
			used++;
	}
}

void nlog(const char *fmt, ...)
{
	char buf[192];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n >= (int)sizeof(buf))
		n = (int)sizeof(buf) - 1;
	if (n == 0 || buf[n - 1] != '\n') {
		if (n + 1 < (int)sizeof(buf)) {
			buf[n++] = '\n';
			buf[n] = '\0';
		}
	}
	ring_put(buf, n);
}

int64_t mbedtls_ms_time(void);
int64_t mbedtls_ms_time(void)
{
	return (int64_t)to_ms_since_boot(get_absolute_time());
}

void netlog_dump(void)
{
	int start = (head + NETLOG_SIZE - used) % NETLOG_SIZE;
	for (int i = 0; i < used; i++)
		putchar(ring[(start + i) % NETLOG_SIZE]);
	fflush(stdout);
}
