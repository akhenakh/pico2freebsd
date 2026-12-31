/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * M5 combined boot: Pico SDK core 0 brings up the RP2350 runtime, launches
 * the existing CYW43439/lwIP/SSH network stack on core 1, then hands core 0
 * over to the FreeBSD 15.2 kernel linked at 0x10100000.  The two cores talk
 * only through the shared-SRAM mailboxes in src/mailbox.c.
 */
#include <stdint.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/cyw43_arch.h"

#include "mailbox.h"
#include "net.h"
#include "netlog.h"
#include "netcmd.h"
#include "ssh.h"
#include "wifi.h"

#ifndef PICO2BSD_WIFI_SSID
#define PICO2BSD_WIFI_SSID ""
#endif
#ifndef PICO2BSD_WIFI_PASS
#define PICO2BSD_WIFI_PASS ""
#endif

#define FREEBSD_FLASH_BASE 0x10100000u

static uint32_t core1_stack[4096] __attribute__((aligned(8)));

/* Core 0 belongs to FreeBSD, so core 1 must not depend on Pico SDK's
 * core-0-owned default alarm pool/IRQ to implement sleep_ms(). */
void
__wrap_sleep_ms(uint32_t ms)
{
	busy_wait_us(ms * 1000u);
}

static void core1_main(void)
{
	int rc = wifi_hw_init();

	if (rc == 0) {
		net_init();
		if (PICO2BSD_WIFI_SSID[0] != '\0') {
			rc = wifi_join(PICO2BSD_WIFI_SSID, PICO2BSD_WIFI_PASS,
			    15000);
			if (rc != 0)
				nlog("wlan0: auto-join failed, use 'wifi join'");
		}
		net_pub_update();
		ssh_server_init();
	} else {
		nlog("netcore: radio init failed (%d)", rc);
	}
	net_pub.ready = 1;
	mb_dmb();
	mb_sev();

	for (;;) {
		cyw43_arch_poll();
		service_net_rpc();
		ssh_poll();
		net_pub_update();
		busy_wait_us(200);
	}
}

int main(void)
{
	multicore_launch_core1_with_stack(core1_main, core1_stack,
	    sizeof(core1_stack));

	/* Let core 1 associate/DHCP and arm the SSH listener before the
	 * FreeBSD kernel starts polling the mailbox. */
	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (!net_pub.ready &&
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
