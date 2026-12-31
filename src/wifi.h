/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * CYW43439 Wi-Fi control for the RP2350 port.
 */
#ifndef PICO2BSD_WIFI_H
#define PICO2BSD_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_MAX_SCAN 16

struct wifi_scan_entry {
	char ssid[33];
	uint8_t bssid[6];
	uint16_t channel;
	int16_t rssi;
	uint8_t auth_mode;
};

int wifi_hw_init(void);
void wifi_poll(void);
int wifi_join(const char *ssid, const char *pass, uint32_t timeout_ms);
int wifi_scan(struct wifi_scan_entry *out, int max);
int wifi_link_status_code(void);
const char *wifi_link_status_name(int status);
void wifi_get_mac(uint8_t mac[6]);
const char *wifi_current_ssid(void);
struct netif *wifi_netif(void);
int wifi_rssi(int32_t *rssi);

#endif
