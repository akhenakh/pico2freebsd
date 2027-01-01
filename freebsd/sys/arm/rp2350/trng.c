/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 hardware true random number generator (TRNG) entropy source.
 * The TRNG collects ROSC samples into the 192-bit EHR; we bypass the
 * decorrelators as the Pico SDK does and feed the raw words to mbedTLS.
 */
#include <sys/param.h>
#include <sys/systm.h>

#define	RP2350_TRNG_BASE	0x400f0000u
#define	TRNG_RNG_ICR		0x108u
#define	TRNG_TRNG_CONFIG	0x10cu
#define	TRNG_TRNG_VALID		0x110u
#define	TRNG_EHR_DATA0		0x114u
#define	TRNG_RND_SOURCE_ENABLE	0x12cu
#define	TRNG_SAMPLE_CNT1	0x130u
#define	TRNG_TRNG_DEBUG_CTRL	0x138u
#define	TRNG_TRNG_BUSY		0x1b8u
#define	TRNG_EHR_WORDS		6

static inline volatile uint32_t *
rp_trng_reg(uint32_t off)
{
	return ((volatile uint32_t *)(uintptr_t)(RP2350_TRNG_BASE + off));
}

int
rp2350_trng_bytes(void *buf, size_t len)
{
	uint8_t *p = buf;
	uint32_t words[TRNG_EHR_WORDS];
	size_t i, nwords;

	while (len > 0) {
		int timeout = 100000;

		*rp_trng_reg(TRNG_SAMPLE_CNT1) = 0;
		*rp_trng_reg(TRNG_TRNG_DEBUG_CTRL) = 0xffffffffu;
		*rp_trng_reg(TRNG_RND_SOURCE_ENABLE) = 0xffffffffu;
		*rp_trng_reg(TRNG_RNG_ICR) = 0xffffffffu;
		while ((*rp_trng_reg(TRNG_TRNG_BUSY) & 1u) != 0 && --timeout > 0)
			;
		if (timeout == 0)
			return (-1);
		if ((*rp_trng_reg(TRNG_TRNG_VALID) & 1u) == 0)
			return (-1);
		for (i = 0; i < TRNG_EHR_WORDS; i++)
			words[i] = *rp_trng_reg(TRNG_EHR_DATA0 + 4u * i);
		*rp_trng_reg(TRNG_TRNG_CONFIG) = (uint32_t)arc4random();
		nwords = MIN(TRNG_EHR_WORDS, (len + 3) / 4);
		for (i = 0; i < nwords && len > 0; i++) {
			uint32_t v = words[i];
			uint8_t bytes[4];
			size_t n = MIN(len, sizeof(bytes));

			for (size_t b = 0; b < n; b++)
				bytes[b] = (uint8_t)(v >> (8 * b));
			memcpy(p, bytes, n);
			p += n;
			len -= n;
		}
	}
	return (0);
}
