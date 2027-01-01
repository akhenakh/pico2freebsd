/* SPDX-License-Identifier: BSD-2-Clause */
/* Keep the core-1 Pico SDK/newlib heap below the FreeBSD SRAM region. */
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

extern char end;
extern char __HeapLimit;

static char *heap_end;

void *
_sbrk(int incr)
{
	char *prev, *next;

	if (heap_end == NULL)
		heap_end = &end;
	prev = heap_end;
	next = prev + incr;
	if (next > &__HeapLimit) {
		errno = ENOMEM;
		return ((void *)-1);
	}
	heap_end = next;
	return (prev);
}
