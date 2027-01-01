/* FreeBSD/RP2350 mbedTLS compat. */
#ifndef _RP2350_TIME_H_
#define _RP2350_TIME_H_
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#include <sys/types.h>
struct tm;
time_t time(time_t *);
#endif
