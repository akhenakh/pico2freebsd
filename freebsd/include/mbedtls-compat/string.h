/* FreeBSD/RP2350 mbedTLS compat: hide POSIX mode so kernel BSD types are visible. */
#ifndef _RP2350_MBEDTLS_STRING_H_
#define _RP2350_MBEDTLS_STRING_H_
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#include <sys/types.h>
#include <sys/libkern.h>
#endif
