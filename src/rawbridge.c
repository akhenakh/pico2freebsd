/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Raw Ethernet bridge on core 1: CYW43439 raw frames in both directions and
 * a pair of lock-free shared-SRAM rings for the FreeBSD network stack on
 * core 0.  No lwIP or socket stack is linked into this image.
 */
#include "rawbridge.h"

#include <string.h>

#include "pico/cyw43_arch.h"
#include "cyw43.h"

struct rb_shared rb_shared;

#if !CYW43_LWIP
/* cyw43_ll_send_ethernet() references this for its is_pbuf=true path, which
 * the raw bridge never uses. */
uint16_t
pbuf_copy_partial(const void *p __unused, void *dataptr __unused,
    uint16_t len __unused, uint16_t offset __unused)
{
	return (0);
}
#endif

static inline void
rb_dmb(void)
{
	__asm volatile("dmb" ::: "memory");
}

static inline void
rb_sev(void)
{
	__asm volatile("sev" ::: "memory");
}

void
rawbridge_init(void)
{
	memset(&rb_shared, 0, sizeof(rb_shared));
	rb_shared.magic = RB_MAGIC;
	cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, rb_shared.mac);
	rb_dmb();
}

void
rawbridge_set_ssid(const char *ssid)
{
	size_t i;

	if (ssid == NULL)
		return;
	for (i = 0; i + 1 < sizeof(rb_shared.ssid) && ssid[i] != '\0'; i++)
		rb_shared.ssid[i] = ssid[i];
	rb_shared.ssid[i] = '\0';
	rb_dmb();
}

void
rawbridge_set_wifi_status(int init_rc, int join_rc)
{
	rb_shared.wifi_init_rc = init_rc;
	rb_shared.wifi_join_rc = join_rc;
	rb_shared.wifi_status = cyw43_wifi_link_status(&cyw43_state,
	    CYW43_ITF_STA);
	rb_dmb();
}

void
rawbridge_set_ready(void)
{
	rb_dmb();
	rb_shared.ready = 1;
	rb_dmb();
	rb_sev();
}

/* CYW43 network callbacks: used directly when CYW43_LWIP=0. */
void
cyw43_cb_tcpip_init(cyw43_t *self __unused, int itf __unused)
{
}

void
cyw43_cb_tcpip_deinit(cyw43_t *self __unused, int itf __unused)
{
}

void
cyw43_cb_tcpip_set_link_up(cyw43_t *self __unused, int itf)
{
	if (itf == CYW43_ITF_STA) {
		rb_shared.link_up = 1;
		rb_dmb();
		rb_sev();
	}
}

void
cyw43_cb_tcpip_set_link_down(cyw43_t *self __unused, int itf)
{
	if (itf == CYW43_ITF_STA) {
		rb_shared.link_up = 0;
		rb_dmb();
		rb_sev();
	}
}

int
cyw43_tcpip_link_status(cyw43_t *self, int itf)
{
	/* wifi_link_status reports CYW43_LINK_JOIN as soon as the join request
	 * is accepted, before association completes.  Only the rawbridge
	 * link-up callback knows the association is really up; this bridge has
	 * no IP stack of its own to wait for. */
	if (itf == CYW43_ITF_STA && rb_shared.link_up)
		return (CYW43_LINK_UP);
	return (cyw43_wifi_link_status(self, itf));
}

void
cyw43_cb_process_ethernet(void *cb_data __unused, int itf, size_t len,
    const uint8_t *buf)
{
	struct rb_ring *rx = &rb_shared.rx;
	uint32_t tail, next;
	struct rb_slot *slot;

	if (itf != CYW43_ITF_STA)
		return;
	if (len < 14 || len > RB_FRAME_MAX) {
		rb_shared.rx_dropped++;
		return;
	}
	rb_dmb();
	tail = rx->tail;
	next = tail + 1;
	if (next - rx->head > RB_RING_SLOTS) {
		rb_shared.rx_dropped++;
		return;
	}
	slot = &rx->slots[tail % RB_RING_SLOTS];
	memcpy(slot->data, buf, len);
	slot->len = (uint32_t)len;
	rb_dmb();
	rx->tail = next;
	rb_dmb();
	rb_sev();
	rb_shared.rx_frames++;
}

void
rawbridge_poll(void)
{
	struct rb_ring *tx = &rb_shared.tx;

	rb_shared.wifi_status = cyw43_wifi_link_status(&cyw43_state,
	    CYW43_ITF_STA);
	rb_dmb();
	while (tx->head != tx->tail) {
		uint32_t idx = tx->head % RB_RING_SLOTS;
		struct rb_slot *slot = &tx->slots[idx];
		uint32_t len = slot->len;
		int rc;

		if (len < 14 || len > RB_FRAME_MAX) {
			rb_shared.tx_dropped++;
		} else {
			rc = cyw43_send_ethernet(&cyw43_state, CYW43_ITF_STA,
			    len, slot->data, false);
			if (rc != 0)
				rb_shared.tx_dropped++;
			else
				rb_shared.tx_frames++;
		}
		tx->head = tx->head + 1;
		rb_dmb();
	}
	rb_sev();
}
