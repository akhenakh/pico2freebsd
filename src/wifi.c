/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * CYW43439 Wi-Fi control for the RP2350 port, built on the BSD-licensed
 * Pico SDK cyw43 driver and lwIP raw API.
 */
#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/netif.h"

#include "netlog.h"
#include "mailbox.h"

static char current_ssid[33];
static uint8_t current_mac[6];
static bool wifi_ready;

static int scan_cb(void *env, const cyw43_ev_scan_result_t *result)
{
	struct {
		struct wifi_scan_entry *out;
		int max;
		int count;
	} *ctx = env;

	if (result == NULL || ctx == NULL)
		return 0;
	if (ctx->count < ctx->max) {
		struct wifi_scan_entry *e = &ctx->out[ctx->count++];
		size_t n = result->ssid_len;
		if (n > sizeof(e->ssid) - 1)
			n = sizeof(e->ssid) - 1;
		memcpy(e->ssid, result->ssid, n);
		e->ssid[n] = '\0';
		memcpy(e->bssid, result->bssid, sizeof(e->bssid));
		e->channel = result->channel;
		e->rssi = result->rssi;
		e->auth_mode = result->auth_mode;
	}
	return 0;
}

int wifi_hw_init(void)
{
	int rc = cyw43_arch_init();

	if (rc != 0) {
		nlog("wlan0: cyw43_arch_init failed (%d)", rc);
		return rc;
	}
	cyw43_arch_enable_sta_mode();
	cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, current_mac);
	nlog("wlan0: CYW43439 gSPI MAC %02x:%02x:%02x:%02x:%02x:%02x",
	    current_mac[0], current_mac[1], current_mac[2],
	    current_mac[3], current_mac[4], current_mac[5]);
	wifi_ready = true;
	return 0;
}

void wifi_poll(void)
{
	if (wifi_ready)
		cyw43_arch_poll();
}

int wifi_join(const char *ssid, const char *pass, uint32_t timeout_ms)
{
	uint32_t auth;

	if (!wifi_ready)
		return -1;
	if (ssid == NULL || ssid[0] == '\0')
		return -1;
	if (pass == NULL)
		pass = "";
	auth = pass[0] != '\0' ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;

	nlog("wlan0: joining \"%s\"%s", ssid,
	    pass[0] != '\0' ? " (WPA2-PSK)" : " (open)");
	cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
	int rc = cyw43_arch_wifi_connect_timeout_ms(ssid, pass, auth, timeout_ms);
	if (rc != 0) {
		nlog("wlan0: join failed (%d)", rc);
		return rc;
	}
	snprintf(current_ssid, sizeof(current_ssid), "%s", ssid);
	nlog("wlan0: link up, ssid \"%s\"", current_ssid);
	return 0;
}

int wifi_scan(struct wifi_scan_entry *out, int max)
{
	struct {
		struct wifi_scan_entry *out;
		int max;
		int count;
	} ctx = { .out = out, .max = max, .count = 0 };
	cyw43_wifi_scan_options_t opts;
	memset(&opts, 0, sizeof(opts));

	if (!wifi_ready || out == NULL || max <= 0)
		return -1;

	int rc = cyw43_wifi_scan(&cyw43_state, &opts, &ctx, scan_cb);
	if (rc != 0)
		return rc;

	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (cyw43_wifi_scan_active(&cyw43_state)) {
		cyw43_arch_poll();
		if (to_ms_since_boot(get_absolute_time()) - start > 10000)
			break;
		sleep_ms(5);
	}
	/* Drain any final result events queued with the completion event. */
	for (int i = 0; i < 10; i++) {
		cyw43_arch_poll();
		sleep_ms(2);
	}
	return ctx.count;
}

int wifi_link_status_code(void)
{
	if (!wifi_ready)
		return CYW43_LINK_DOWN;
	return cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
}

const char *wifi_link_status_name(int status)
{
	switch (status) {
	case CYW43_LINK_DOWN:
		return "down";
	case CYW43_LINK_JOIN:
		return "joined (no IP)";
	case CYW43_LINK_NOIP:
		return "associated (no IP)";
	case CYW43_LINK_UP:
		return "up";
	case CYW43_LINK_FAIL:
		return "join failed";
	case CYW43_LINK_NONET:
		return "no matching network";
	case CYW43_LINK_BADAUTH:
		return "authentication failed";
	default:
		return "unknown";
	}
}

void wifi_get_mac(uint8_t mac[6])
{
	memcpy(mac, current_mac, 6);
}

const char *wifi_current_ssid(void)
{
	return current_ssid[0] != '\0' ? current_ssid : "(not connected)";
}

struct netif *wifi_netif(void)
{
	return &cyw43_state.netif[CYW43_ITF_STA];
}

int wifi_rssi(int32_t *rssi)
{
	if (!wifi_ready || rssi == NULL)
		return -1;
	return cyw43_wifi_get_rssi(&cyw43_state, rssi);
}
