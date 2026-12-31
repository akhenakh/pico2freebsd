/* Minimal FreeBSD <sys/param.h> compatibility layer for the RP2350 port. */
#ifndef _SYS_PARAM_H_
#define _SYS_PARAM_H_
#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef howmany
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#endif
#ifndef nitems
#define nitems(x) (sizeof(x) / sizeof((x)[0]))
#endif
#endif
