/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * mbedTLS configuration for the FreeBSD/RP2350 kernel SSH server.
 * Same crypto profile as the M5 SSH server, but mbedTLS allocations go
 * through the FreeBSD kernel allocator.
 */
#ifndef PICO2BSD_RP2350_MBEDTLS_CONFIG_H
#define PICO2BSD_RP2350_MBEDTLS_CONFIG_H
#ifdef _POSIX_C_SOURCE
#undef _POSIX_C_SOURCE
#endif
#include "mbedtls/mbedtls_config.h"
#include <stddef.h>
void *rp_mbedtls_calloc(size_t, size_t);
void rp_mbedtls_free(void *);
void rp_mbedtls_exit(int);
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_PLATFORM_CALLOC_MACRO rp_mbedtls_calloc
#define MBEDTLS_PLATFORM_FREE_MACRO rp_mbedtls_free
#define MBEDTLS_PLATFORM_EXIT_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_PLATFORM_STD_EXIT rp_mbedtls_exit
#undef MBEDTLS_FS_IO
#undef MBEDTLS_PSA_CRYPTO_C
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C
#undef MBEDTLS_PSA_KEY_STORE_DYNAMIC
#undef MBEDTLS_LMS_C
#undef MBEDTLS_SSL_PROTO_TLS1_3
#undef MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#undef MBEDTLS_NET_C
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_DEBUG_C
#undef MBEDTLS_HAVE_TIME_DATE
#undef MBEDTLS_PEM_PARSE_C
#undef MBEDTLS_PEM_WRITE_C
#undef MBEDTLS_PKCS5_C
#undef MBEDTLS_PKCS12_C
#undef MBEDTLS_PK_WRITE_C
#endif
