/* Minimal FreeBSD <sys/limits.h> compatibility layer for the RP2350 port. */
#ifndef _SYS_LIMITS_H_
#define _SYS_LIMITS_H_
#include <limits.h>
#ifndef LONG_BIT
#define LONG_BIT 32
#endif
#ifndef WORD_BIT
#define WORD_BIT 32
#endif
#endif
