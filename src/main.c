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

#include "rawbridge.h"

#ifndef PICO2BSD_WIFI_SSID
#define PICO2BSD_WIFI_SSID ""
#endif
#ifndef PICO2BSD_WIFI_PASS
#define PICO2BSD_WIFI_PASS ""
#endif

#define FREEBSD_FLASH_BASE 0x10100000u

static uint32_t core1_stack[2048] __attribute__((aligned(8)));

/* Core 0 belongs to FreeBSD, so core 1 must not depend on Pico SDK's
 * core-0-owned default alarm pool/IRQ to implement sleep_ms(). */
void
__wrap_sleep_ms(uint32_t ms)
{
	busy_wait_us(ms * 1000u);
}

static void
core1_main(void)
{
	int init_rc = cyw43_arch_init();
	int join_rc = 0;

	if (init_rc == 0) {
		uint32_t auth = PICO2BSD_WIFI_PASS[0] != '\0' ?
		    CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;

		cyw43_arch_enable_sta_mode();
		rawbridge_init();
		rawbridge_set_ssid(PICO2BSD_WIFI_SSID);
		if (PICO2BSD_WIFI_SSID[0] != '\0') {
			join_rc = cyw43_arch_wifi_connect_timeout_ms(
			    PICO2BSD_WIFI_SSID, PICO2BSD_WIFI_PASS, auth, 15000);
			if (join_rc == 0)
				rawbridge_set_ssid(PICO2BSD_WIFI_SSID);
		}
	}
	rawbridge_set_wifi_status(init_rc, join_rc);
	rawbridge_set_ready();

	for (;;) {
		cyw43_arch_poll();
		rawbridge_poll();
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
