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

#ifdef RP2350_NET_ETHERNET
#include "rawbridge_abi.h"
#include "rawbridge_addrs.h"
#endif

#define	RP_FLASH_BASE		0x10000000u
#define	RP_FLASH_SECTOR_SIZE	4096u
#define	RP_FLASH_MAGIC		0x50425344u	/* "PBSD" */
#define	RP_BOOTRAM_BASE		0x400e0000u
#define	RP_BOOTRAM_LOCK0	(0x0000080cu + 1u * 4u)	/* BOOTROM_LOCK_FLASH_OP */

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

#ifdef RP2350_NET_ETHERNET
static struct rb_shared * const rp_flash_rb =
    (struct rb_shared *)(uintptr_t)RP_RAWBRIDGE_ADDR;

static int
rp_flash_park_core1(void)
{
	int i;

	rp_flash_rb->flash_ack = 0;
	rp_flash_rb->flash_req = 1;
	__asm volatile("dmb\n\tsev" ::: "memory");
	for (i = 0; i < 1000; i++) {
		if (rp_flash_rb->flash_ack != 0)
			return (0);
		DELAY(100);
	}
	rp_flash_rb->flash_req = 0;
	__asm volatile("dmb\n\tsev" ::: "memory");
	return (-1);
}

static void
rp_flash_resume_core1(void)
{
	rp_flash_rb->flash_req = 0;
	__asm volatile("dmb\n\tsev" ::: "memory");
}
#else
static int
rp_flash_park_core1(void)
{
	return (0);
}

static void
rp_flash_resume_core1(void)
{
}
#endif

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
	volatile uint32_t *lock;
	uint32_t fnaddr, primask;
	int rc;

	fnaddr = rp_rom_lookup('F' | ('O' << 8));
	if (fnaddr == 0)
		return (-1);
	rp_flash_op_fn fn = (rp_flash_op_fn)(uintptr_t)fnaddr;

	__asm volatile("mrs %0, primask\n\tcpsid i"
	    : "=r"(primask) :: "memory");
	lock = (volatile uint32_t *)(uintptr_t)
	    (RP_BOOTRAM_BASE + RP_BOOTRAM_LOCK0);
	if (*lock == 0) {
		__asm volatile("msr primask, %0" :: "r"(primask) : "memory");
		return (-19);	/* BOOTROM_ERROR_LOCK_REQUIRED */
	}
	__asm volatile("dmb" ::: "memory");
	/* Runtime address space (bit 0), secure level 1, op in bits 18:16. */
	rc = fn((1u << 8) | (1u << 0) | (op << 16), addr, size, buf);
	__asm volatile("dmb" ::: "memory");
	*lock = 0;
	__asm volatile("dmb" ::: "memory");
	__asm volatile("msr primask, %0" :: "r"(primask) : "memory");
	return (rc);
}

const void *
rp_flash_key_ptr(unsigned slot, size_t *lenp)
{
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
}

int
rp_flash_key_save(unsigned slot, const void *data, size_t len)
{
	uint8_t chunk[256];
	const uint8_t *src = data;
	uint32_t offset;
	size_t total, i;
	int rc;

	if (slot > 1 || data == NULL || len == 0 ||
	    len > RP_FLASH_SECTOR_SIZE - sizeof(struct rp_flash_hdr) - 256)
		return (-1);
	offset = RP_FLASH_BASE + rp_flash_slot_off[slot];
	if (rp_flash_park_core1() != 0)
		return (-1);
	rc = rp_flash_op(0, offset, RP_FLASH_SECTOR_SIZE, NULL);
	if (rc != 0)
		goto out;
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
		rc = rp_flash_op(1, offset + (uint32_t)pos, 256, chunk);
		if (rc != 0)
			break;
	}
out:
	rp_flash_resume_core1();
	return (rc);
}
