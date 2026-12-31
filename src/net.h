/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * lwIP network services for the RP2350 port: configuration, DNS, TCP HTTP
 * client and ICMP echo.
 */
#ifndef PICO2BSD_NET_H
#define PICO2BSD_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct net_info {
	uint8_t mac[6];
	char ip[16];
	char mask[16];
	char gw[16];
	bool link_up;
	bool up;
	bool dhcp_bound;
	bool have_ip;
};

void net_init(void);
void net_info(struct net_info *info);
int net_resolve(const char *host, uint32_t timeout_ms, char *ip_out,
    size_t ip_out_len);
int net_http_get(const char *url, char *out, size_t out_cap,
    size_t *out_len, char *err, size_t err_cap);
int net_ping(const char *host, int count, char *out, size_t out_cap);

#endif
