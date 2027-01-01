/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Small flash-backed key store for the RP2350 port. Uses the RP2350 boot ROM
 * flash_op service (addressed through the bootrom lookup pointer at 0x16) so
 * the same code works on hardware and rp2350sim. Two reserved 4 KiB sectors at
 * the top of the 4 MiB flash hold the SSH authorized key and host key.
 */
#include <sys/param.h>
#include <sys/systm.h>

#define	RP_FLASH_BASE		0x10000000u
#define	RP_FLASH_SECTOR_SIZE	4096u
#define	RP_FLASH_MAGIC		0x50425344u	/* "PBSD" */

struct rp_flash_hdr {
	uint32_t magic;
	uint32_t len;
};

static const uint32_t rp_flash_slot_off[2] = {
	0x3fe000u,	/* 0: authorized_keys text */
	0x3ff000u,	/* 1: SSH host key DER */
};

typedef uint32_t (*rp_rom_lookup_fn)(uint32_t code, uint32_t mask);
typedef int (*rp_flash_op_fn)(uint32_t flags, uint32_t addr,
    uint32_t size, uint8_t *buf);

#ifndef RP2350_M5_NET
static uint32_t
rp_rom_lookup(uint32_t code)
{
	uint32_t ptr = *(volatile uint16_t *)(uintptr_t)0x16;

	if (ptr == 0)
		return (0);
	return (((rp_rom_lookup_fn)(uintptr_t)ptr)(code, 0x4)); /* ARM SEC */
}

static int
rp_flash_op(uint32_t op, uint32_t addr, uint32_t size, uint8_t *buf)
{
	uint32_t fnaddr = rp_rom_lookup('F' | ('O' << 8));

	if (fnaddr == 0)
		return (-1);
	rp_flash_op_fn fn = (rp_flash_op_fn)(uintptr_t)fnaddr;
	/* flags: storage address space, secure level 1, op in bits 18:16 */
	return (fn((1u << 8) | (op << 16), addr, size, buf));
}
#endif

const void *
rp_flash_key_ptr(unsigned slot, size_t *lenp)
{
#ifndef RP2350_M5_NET
	const volatile struct rp_flash_hdr *hdr;
	const uint8_t *data;
	size_t len;

	if (slot > 1)
		return (NULL);
	hdr = (const volatile struct rp_flash_hdr *)(uintptr_t)
	    (RP_FLASH_BASE + rp_flash_slot_off[slot]);
	if (hdr->magic != RP_FLASH_MAGIC)
		return (NULL);
	len = hdr->len;
	if (len == 0 || len > RP_FLASH_SECTOR_SIZE - sizeof(*hdr))
		return (NULL);
	data = (const uint8_t *)(uintptr_t)(RP_FLASH_BASE +
	    rp_flash_slot_off[slot] + sizeof(*hdr));
	if (lenp != NULL)
		*lenp = len;
	return (data);
#else
	(void)slot; (void)lenp;
	return (NULL);
#endif
}

int
rp_flash_key_save(unsigned slot, const void *data, size_t len)
{
#ifndef RP2350_M5_NET
	uint8_t chunk[256];
	const uint8_t *src = data;
	uint32_t offset;
	size_t total, i;

	if (slot > 1 || data == NULL || len == 0 ||
	    len > RP_FLASH_SECTOR_SIZE - sizeof(struct rp_flash_hdr) - 256)
		return (-1);
	offset = rp_flash_slot_off[slot];
	if (rp_flash_op(0, offset, RP_FLASH_SECTOR_SIZE, NULL) != 0)
		return (-1);
	total = (sizeof(struct rp_flash_hdr) + len + 255u) & ~255u;
	for (size_t pos = 0; pos < total; pos += 256) {
		for (i = 0; i < 256; i++) {
			size_t off = pos + i;

			if (off < 4) {
				uint32_t v = RP_FLASH_MAGIC;
				chunk[i] = (uint8_t)(v >> (off * 8));
			} else if (off < 8) {
				uint32_t v = (uint32_t)len;
				chunk[i] = (uint8_t)(v >> ((off - 4) * 8));
			} else if (off - 8 < len) {
				chunk[i] = src[off - 8];
			} else {
				chunk[i] = 0xff;
			}
		}
		if (rp_flash_op(1, offset + (uint32_t)pos, 256, chunk) != 0)
			return (-1);
	}
	return (0);
#else
	(void)slot; (void)data; (void)len;
	return (-1);
#endif
}
