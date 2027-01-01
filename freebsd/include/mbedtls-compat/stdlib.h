/* FreeBSD/RP2350 mbedTLS compat: kernel allocation is via mbedtls platform. */
#ifndef _RP2350_STDLIB_H_
#define _RP2350_STDLIB_H_
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#include <sys/types.h>
#ifndef NULL
#define NULL ((void *)0)
#endif
void *rp_mbedtls_calloc(size_t, size_t);
void rp_mbedtls_free(void *);
#endif
