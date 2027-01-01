/* FreeBSD/RP2350 mbedTLS compat: kernel printf/snprintf, no stdio streams. */
#ifndef _RP2350_STDIO_H_
#define _RP2350_STDIO_H_
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#include <sys/types.h>
#include <sys/stdarg.h>
typedef struct rp_mbedtls_file FILE;
int printf(const char *, ...);
int snprintf(char *, size_t, const char *, ...);
#endif
