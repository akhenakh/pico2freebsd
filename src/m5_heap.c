/* SPDX-License-Identifier: BSD-2-Clause */
/* Keep the Pico SDK/newlib heap below the FreeBSD SRAM region (0x20040000). */
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

extern char end;
extern char __HeapLimit;

static char *m5_heap_end;

void *
_sbrk(int incr)
{
	char *prev, *next;

	if (m5_heap_end == NULL)
		m5_heap_end = &end;
	prev = m5_heap_end;
	next = prev + incr;
	if (next > &__HeapLimit) {
		errno = ENOMEM;
		return ((void *)-1);
	}
	m5_heap_end = next;
	return (prev);
}
