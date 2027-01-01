/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Shared-memory raw Ethernet bridge ABI between Pico SDK core 1 (CYW43439
 * Wi-Fi driver) and the FreeBSD kernel on core 0.  The global rb_shared
 * instance lives in core 1 SRAM; both sides address it by its link-time
 * address extracted from the Pico ELF.
 */
#ifndef PICO2BSD_RAWBRIDGE_ABI_H
#define PICO2BSD_RAWBRIDGE_ABI_H

#include <stdint.h>

#define RB_FRAME_MAX	1536
#define RB_RING_SLOTS	4
#define RB_MAGIC	0x50324252u	/* "P2BR" */

struct rb_slot {
	volatile uint32_t len;
	uint8_t data[RB_FRAME_MAX];
};

struct rb_ring {
	volatile uint32_t head;	/* consumer index */
	volatile uint32_t tail;	/* producer index */
	struct rb_slot slots[RB_RING_SLOTS];
};

struct rb_shared {
	volatile uint32_t magic;
	volatile uint32_t ready;
	volatile uint32_t link_up;
	volatile uint32_t tx_dropped;
	volatile uint32_t rx_dropped;
	volatile uint32_t tx_frames;
	volatile uint32_t rx_frames;
	volatile int32_t wifi_init_rc;
	volatile int32_t wifi_join_rc;
	volatile int32_t wifi_status;
	volatile uint32_t flash_req;
	volatile uint32_t flash_ack;
	uint8_t mac[6];
	uint8_t pad0[2];
	char ssid[33];
	uint8_t pad1[3];
	struct rb_ring tx;	/* core 0 -> core 1 frames */
	struct rb_ring rx;	/* core 1 -> core 0 frames */
};

extern struct rb_shared rb_shared;

#endif
