/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Combined image boot: Pico SDK core 0 brings up the runtime, launches a raw
 * CYW43439 Ethernet bridge on core 1 (no lwIP, SSH or mbedTLS), then hands
 * core 0 over to the FreeBSD 15.2 kernel linked at 0x10100000.  Core 1 and
 * core 0 exchange raw Ethernet frames through src/rawbridge.c.
 */
#include <stdint.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"
#include "pico/platform.h"
#include "cyw43.h"

#include "rawbridge.h"

#ifndef PICO2BSD_WIFI_SSID
#define PICO2BSD_WIFI_SSID ""
#endif
#ifndef PICO2BSD_WIFI_PASS
#define PICO2BSD_WIFI_PASS ""
#endif

#define FREEBSD_FLASH_BASE 0x10100000u
#define WIFI_INITIAL_WAIT_US 8000000u
#define WIFI_RETRY_US 1000000u
#define WIFI_JOIN_TIMEOUT_US 10000000u

static uint32_t core1_stack[2048] __attribute__((aligned(8)));

/* Park core 1 in SRAM while core 0 erases/programs flash: XIP is unavailable
 * during the boot ROM flash_op, so neither core may fetch instructions from
 * flash until the operation completes. */
static void __no_inline_not_in_flash_func(core1_flash_park)(void)
{
	rb_shared.flash_ack = 1;
	__asm volatile("dmb" ::: "memory");
	while (rb_shared.flash_req != 0)
		__asm volatile("nop");
	rb_shared.flash_ack = 0;
	__asm volatile("dmb\n\tsev" ::: "memory");
}

/* Core 0 belongs to FreeBSD, so core 1 must not depend on Pico SDK's
 * core-0-owned default alarm pool/IRQ to implement delays. */
void
__wrap_sleep_ms(uint32_t ms)
{
	busy_wait_us(ms * 1000u);
}

void __real_cyw43_delay_ms(uint32_t ms);
void __real_cyw43_delay_us(uint32_t us);

void
__wrap_cyw43_delay_ms(uint32_t ms)
{
	/* During bring-up core 0 still owns the default alarm pool, so use the
	 * SDK wait (which also advances cleanly in rp2350sim).  Once core 0 has
	 * been handed to FreeBSD only core-1 busy waits are safe. */
	if (!rb_shared.ready) {
		__real_cyw43_delay_ms(ms);
		return;
	}
	busy_wait_us(ms * 1000u);
}

void
__wrap_cyw43_delay_us(uint32_t us)
{
	if (!rb_shared.ready) {
		__real_cyw43_delay_us(us);
		return;
	}
	busy_wait_us(us);
}

struct wifi_state {
	int	init_rc;
	int	join_rc;
	int	joining;
	uint32_t auth;
	uint32_t join_time;
};

/* Keep a join request alive without the SDK's timeout helper, which waits on
 * the default alarm pool and cannot be used after core 0 enters FreeBSD. */
static void
wifi_start_join(struct wifi_state *ws)
{
	ws->join_rc = cyw43_arch_wifi_connect_async(PICO2BSD_WIFI_SSID,
	    PICO2BSD_WIFI_PASS, ws->auth);
	ws->joining = (ws->join_rc == 0);
	ws->join_time = time_us_32();
	rawbridge_set_wifi_status(ws->init_rc, ws->join_rc);
}

static void
wifi_tick(struct wifi_state *ws)
{
	int status;
	uint32_t elapsed;

	if (ws->init_rc != 0 || PICO2BSD_WIFI_SSID[0] == '\0')
		return;
	if (rb_shared.link_up) {
		ws->joining = 0;
		return;
	}
	status = cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
	elapsed = time_us_32() - ws->join_time;
	if (!ws->joining) {
		if (status == CYW43_LINK_DOWN ||
		    status == CYW43_LINK_NONET ||
		    status == CYW43_LINK_FAIL ||
		    status == CYW43_LINK_BADAUTH)
			wifi_start_join(ws);
		else if (status == CYW43_LINK_JOIN) {
			ws->joining = 1;
			ws->join_time = time_us_32();
		}
		return;
	}
	if (status == CYW43_LINK_NONET ||
	    status == CYW43_LINK_FAIL ||
	    status == CYW43_LINK_BADAUTH ||
	    status == CYW43_LINK_DOWN) {
		if (elapsed >= WIFI_RETRY_US)
			wifi_start_join(ws);
	} else if (status == CYW43_LINK_JOIN &&
	    elapsed >= WIFI_JOIN_TIMEOUT_US) {
		wifi_start_join(ws);
	}
}

static void
core1_main(void)
{
	struct wifi_state ws = {0};
	uint32_t start;

	ws.init_rc = cyw43_arch_init();
	if (ws.init_rc == 0) {
		ws.auth = PICO2BSD_WIFI_PASS[0] != '\0' ?
		    CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;
		cyw43_arch_enable_sta_mode();
		rawbridge_init();
		rawbridge_set_ssid(PICO2BSD_WIFI_SSID);
		if (PICO2BSD_WIFI_SSID[0] != '\0' &&
		    cyw43_arch_wifi_connect_async(PICO2BSD_WIFI_SSID,
			    PICO2BSD_WIFI_PASS, ws.auth) == 0) {
			ws.joining = 1;
			ws.join_time = time_us_32();
		}
		start = time_us_32();
		while (ws.joining && !rb_shared.link_up &&
		    (uint32_t)(time_us_32() - start) < WIFI_INITIAL_WAIT_US) {
			cyw43_arch_poll();
			wifi_tick(&ws);
			busy_wait_us(200);
		}
	}
	rawbridge_set_wifi_status(ws.init_rc, ws.join_rc);
	rawbridge_set_ready();

	for (;;) {
		if (rb_shared.flash_req != 0)
			core1_flash_park();
		cyw43_arch_poll();
		rawbridge_poll();
		wifi_tick(&ws);
		busy_wait_us(200);
	}
}

int
main(void)
{
	uint32_t start;

	multicore_launch_core1_with_stack(core1_main, core1_stack,
	    sizeof(core1_stack));

	start = to_ms_since_boot(get_absolute_time());
	while (rb_shared.ready == 0 &&
	    to_ms_since_boot(get_absolute_time()) - start < 15000)
		busy_wait_us(2000);

	__asm volatile("cpsid i" ::: "memory");
	volatile uint32_t *vec = (volatile uint32_t *)FREEBSD_FLASH_BASE;
	uint32_t reset = vec[1];
	__asm volatile("dmb\n\tisb" ::: "memory");
	((void (*)(void))(uintptr_t)reset)();
	for (;;)
		;
}
