/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 kernel entry point.
 *
 * Core 0 ("OS core") owns the kernel shell, filesystem and USB CDC console.
 * Core 1 ("network core") owns the CYW43439, lwIP, DNS/DHCP/TCP and the SSH
 * server. Commands and output cross between cores through shared-SRAM
 * mailboxes (src/mailbox.c).
 */
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/multicore.h"
#include "pico/cyw43_arch.h"

#include "fs.h"
#include "kernel.h"
#include "mailbox.h"
#include "net.h"
#include "netcmd.h"
#include "netlog.h"
#include "shell.h"
#include "ssh.h"
#include "wifi.h"

#ifndef PICO2BSD_WIFI_SSID
#define PICO2BSD_WIFI_SSID ""
#endif
#ifndef PICO2BSD_WIFI_PASS
#define PICO2BSD_WIFI_PASS ""
#endif

static uint32_t core1_stack[8192] __attribute__((aligned(8)));

static void core1_main(void)
{
	/* Network core: radio + lwIP + SSH, and shell command execution over RPC. */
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
	stdio_init_all();

	/* Give the USB CDC host time to enumerate before the kernel banner. */
	for (int i = 0; i < 1000 && !stdio_usb_connected(); i++)
		sleep_ms(2);

	kernel_init();
	fs_init();
	klog("pico2bsd: ramfs mounted on / (%u KiB)", FS_DATA_POOL / 1024);
	klog("pico2bsd: starting network core (core 1: CYW43439 + lwIP + SSH)");

	multicore_launch_core1_with_stack(core1_main, core1_stack,
	    sizeof(core1_stack));

	/* Wait briefly for the network core to publish its identity. */
	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (!net_pub.ready &&
	    to_ms_since_boot(get_absolute_time()) - start < 5000)
		sleep_ms(5);
	netlog_dump();

	shell_init();
	for (;;) {
		shell_poll();
		service_shell_rpc();
		sleep_ms(2);
	}
}
