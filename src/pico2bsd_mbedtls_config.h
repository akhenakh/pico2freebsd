/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * mbedTLS configuration for the FreeBSD/RP2350 SSH server. The stock mbedTLS
 * configuration supplies RSA/AES/CTR/ECDH/Curve25519/SHA-2/bignum; we only
 * disable the Unix/Windows platform entropy source and use the Pico TRNG
 * through MBEDTLS_ENTROPY_HARDWARE_ALT.
 */
#ifndef PICO2BSD_MBEDTLS_CONFIG_H
#define PICO2BSD_MBEDTLS_CONFIG_H
#include "mbedtls/mbedtls_config.h"
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_NET_C
#endif
