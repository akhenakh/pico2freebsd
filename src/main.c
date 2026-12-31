/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 kernel entry point.
 */
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/cyw43_arch.h"

#include "kernel.h"
#include "net.h"
#include "shell.h"
#include "wifi.h"

#ifndef PICO2BSD_WIFI_SSID
#define PICO2BSD_WIFI_SSID ""
#endif
#ifndef PICO2BSD_WIFI_PASS
#define PICO2BSD_WIFI_PASS ""
#endif

int main(void)
{
	stdio_init_all();

	/* Give the USB CDC host time to enumerate before the kernel banner. */
	for (int i = 0; i < 1000 && !stdio_usb_connected(); i++)
		sleep_ms(2);

	kernel_init();

	int rc = wifi_hw_init();
	if (rc == 0) {
		net_init();
		if (PICO2BSD_WIFI_SSID[0] != '\0') {
			rc = wifi_join(PICO2BSD_WIFI_SSID, PICO2BSD_WIFI_PASS,
			    15000);
			if (rc != 0)
				klog("wlan0: auto-join failed, use 'wifi join'");
		}
	}

	shell_init();
	for (;;) {
		wifi_poll();
		shell_poll();
		sleep_ms(2);
	}
}
