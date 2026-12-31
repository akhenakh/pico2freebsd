/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Network-side command handler (runs on the network core).
 */
#include "netcmd.h"

#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/dhcp.h"
#include "lwip/netif.h"

#include "mailbox.h"
#include "net.h"
#include "netlog.h"
#include "wifi.h"

struct nout {
	char *buf;
	size_t cap;
	size_t len;
};

static void nout_add(struct nout *o, const char *fmt, ...)
{
	if (o->buf == NULL || o->len + 1 >= o->cap)
		return;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= o->cap - o->len)
		o->len = o->cap - 1;
	else
		o->len += (size_t)n;
}

static char *next_tok(char **cursor)
{
	char *s = *cursor;
	char *start;

	while (*s == ' ' || *s == '\t')
		s++;
	if (*s == '\0') {
		*cursor = s;
		return NULL;
	}
	if (*s == '"') {
		start = ++s;
		while (*s != '\0' && *s != '"')
			s++;
		if (*s == '"')
			*s++ = '\0';
	} else {
		start = s;
		while (*s != '\0' && *s != ' ' && *s != '\t')
			s++;
		if (*s != '\0')
			*s++ = '\0';
	}
	*cursor = s;
	return start;
}

static const char *auth_name(uint8_t auth)
{
	switch (auth & 0x7f) {
	case 0:
		return "open";
	case 2:
		return "wpa";
	case 4:
		return "wpa2";
	case 6:
		return "wpa2/wpa";
	default:
		return "other";
	}
}

static void cmd_ifconfig(struct nout *o)
{
	struct net_info info;
	int status = wifi_link_status_code();
	int32_t rssi = 0;

	net_info(&info);
	nout_add(o, "wlan0: flags=%04x<UP%s,SIMPLEX,MULTICAST> mtu 1500\n",
	    0x8843, info.link_up ? ",RUNNING" : "");
	nout_add(o, "\tether %02x:%02x:%02x:%02x:%02x:%02x\n",
	    info.mac[0], info.mac[1], info.mac[2],
	    info.mac[3], info.mac[4], info.mac[5]);
	if (info.have_ip)
		nout_add(o,
		    "\tinet %s netmask 0xffffff00 broadcast 10.0.2.255\n",
		    info.ip);
	else
		nout_add(o, "\tinet 0.0.0.0 netmask 0xff000000\n");
	nout_add(o, "\tgw %s\n", info.gw);
	nout_add(o, "\tdhcp %s\n", info.dhcp_bound ? "bound" : "not bound");
	nout_add(o, "\tstatus: %s\n", wifi_link_status_name(status));
	nout_add(o, "\tssid \"%s\"\n", wifi_current_ssid());
	if (wifi_rssi(&rssi) == 0)
		nout_add(o, "\trssi %ld dBm\n", (long)rssi);
}

static void cmd_wifi(struct nout *o, int argc, char **argv)
{
	char *sub = argc >= 2 ? argv[1] : "status";

	if (strcmp(sub, "scan") == 0) {
		struct wifi_scan_entry entries[WIFI_MAX_SCAN];
		int n = wifi_scan(entries, WIFI_MAX_SCAN);
		if (n < 0) {
			nout_add(o, "wifi: scan failed (%d)\n", n);
			return;
		}
		nout_add(o, "%-32s %-17s %4s %5s  %s\n",
		    "SSID", "BSSID", "CHAN", "RSSI", "AUTH");
		for (int i = 0; i < n; i++) {
			struct wifi_scan_entry *e = &entries[i];
			nout_add(o,
			    "%-32s %02x:%02x:%02x:%02x:%02x:%02x %4u %5d  %s\n",
			    e->ssid, e->bssid[0], e->bssid[1], e->bssid[2],
			    e->bssid[3], e->bssid[4], e->bssid[5],
			    (unsigned)e->channel, (int)e->rssi,
			    auth_name(e->auth_mode));
		}
		nout_add(o, "wifi: %d network%s found\n", n,
		    n == 1 ? "" : "s");
		return;
	}
	if (strcmp(sub, "join") == 0) {
		if (argc < 3) {
			nout_add(o, "usage: wifi join SSID [PASSWORD]\n");
			return;
		}
		const char *ssid = argv[2];
		const char *pass = argc >= 4 ? argv[3] : "";
		int rc = wifi_join(ssid, pass, 15000);
		if (rc != 0) {
			nout_add(o, "wifi: join failed (%d: %s)\n", rc,
			    wifi_link_status_name(wifi_link_status_code()));
			return;
		}
		struct net_info info;
		net_info(&info);
		nout_add(o, "wifi: connected to \"%s\", ip %s\n", ssid,
		    info.ip);
		return;
	}
	if (strcmp(sub, "status") == 0 || strcmp(sub, "list") == 0) {
		struct net_info info;
		int status = wifi_link_status_code();
		int32_t rssi = 0;
		net_info(&info);
		nout_add(o, "wifi: ssid=\"%s\" link=%s ip=%s\n",
		    wifi_current_ssid(), wifi_link_status_name(status),
		    info.ip);
		if (wifi_rssi(&rssi) == 0)
			nout_add(o, "wifi: rssi=%ld dBm\n", (long)rssi);
		return;
	}
	nout_add(o, "usage: wifi [status|scan|join SSID [PASSWORD]]\n");
}

static void cmd_dhcp(struct nout *o, int argc, char **argv)
{
	struct netif *nif = wifi_netif();

	if (argc >= 2 && strcmp(argv[1], "renew") == 0) {
		if (wifi_link_status_code() < CYW43_LINK_JOIN) {
			nout_add(o, "dhcp: wlan0 is not associated\n");
			return;
		}
		cyw43_arch_lwip_begin();
		dhcp_start(nif);
		cyw43_arch_lwip_end();
		uint32_t start = to_ms_since_boot(get_absolute_time());
		while (!dhcp_supplied_address(nif)) {
			cyw43_arch_poll();
			service_net_rpc();
			if (to_ms_since_boot(get_absolute_time()) - start > 10000)
				break;
			sleep_ms(5);
		}
	}
	struct net_info info;
	net_info(&info);
	nout_add(o, "dhcp: %s ip=%s mask=%s gw=%s\n",
	    info.dhcp_bound ? "bound" : "not bound",
	    info.ip, info.mask, info.gw);
}

static void cmd_fetch(struct nout *o, const char *url)
{
	static char response[1800];
	char err[64];
	size_t len = 0;

	int rc = net_http_get(url, response, sizeof(response), &len, err,
	    sizeof(err));
	if (rc != 0) {
		nout_add(o, "fetch: %s\n", err[0] != '\0' ? err : "failed");
		return;
	}
	if (len > 0)
		nout_add(o, "%.*s", (int)len, response);
	if (len == 0 || response[len - 1] != '\n')
		nout_add(o, "\n");
	nout_add(o, "fetch: received %u bytes\n", (unsigned)len);
}

void net_pub_update(void)
{
	struct net_info info;
	int status = wifi_link_status_code();

	net_info(&info);
	for (int i = 0; i < 6; i++)
		net_pub.mac[i] = info.mac[i];
	strncpy(net_pub.ssid, wifi_current_ssid(), sizeof(net_pub.ssid) - 1);
	net_pub.ssid[sizeof(net_pub.ssid) - 1] = '\0';
	strncpy(net_pub.ip, info.ip, sizeof(net_pub.ip) - 1);
	net_pub.ip[sizeof(net_pub.ip) - 1] = '\0';
	strncpy(net_pub.mask, info.mask, sizeof(net_pub.mask) - 1);
	net_pub.mask[sizeof(net_pub.mask) - 1] = '\0';
	strncpy(net_pub.gw, info.gw, sizeof(net_pub.gw) - 1);
	net_pub.gw[sizeof(net_pub.gw) - 1] = '\0';
	net_pub.link = (uint32_t)status;
	net_pub.dhcp_bound = info.dhcp_bound ? 1 : 0;
	mb_dmb();
}

int netcmd_exec(const char *line, char *out, size_t out_cap, size_t *out_len)
{
	struct nout o = { .buf = out, .cap = out_cap, .len = 0 };
	char buf[MB_MAX_CMD];
	char *argv[10];
	int argc = 0;

	if (out != NULL && out_cap > 0)
		out[0] = '\0';
	if (line == NULL)
		return 1;
	strncpy(buf, line, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';
	char *cursor = buf;
	while (argc < (int)(sizeof(argv) / sizeof(argv[0]))) {
		char *tok = next_tok(&cursor);
		if (tok == NULL)
			break;
		argv[argc++] = tok;
	}
	if (argc == 0) {
		if (out_len != NULL)
			*out_len = 0;
		return 0;
	}
	int rc = 0;
	if (strcmp(argv[0], "ifconfig") == 0) {
		cmd_ifconfig(&o);
	} else if (strcmp(argv[0], "wifi") == 0) {
		cmd_wifi(&o, argc, argv);
	} else if (strcmp(argv[0], "dhcp") == 0) {
		cmd_dhcp(&o, argc, argv);
	} else if (strcmp(argv[0], "ping") == 0) {
		if (argc < 2) {
			nout_add(&o, "usage: ping HOST [COUNT]\n");
			rc = 1;
		} else {
			rc = net_ping(argv[1], argc >= 3 ? atoi(argv[2]) : 4,
			    out + o.len, out_cap - o.len);
			o.len = strlen(out);
		}
	} else if (strcmp(argv[0], "fetch") == 0 ||
	    strcmp(argv[0], "wget") == 0) {
		if (argc < 2) {
			nout_add(&o, "usage: fetch URL\n");
			rc = 1;
		} else {
			cmd_fetch(&o, argv[1]);
		}
	} else {
		nout_add(&o, "%s: not a network command\n", argv[0]);
		rc = 1;
	}
	if (out_len != NULL)
		*out_len = o.len;
	return rc;
}

void service_net_rpc(void)
{
	static char cmd[MB_MAX_CMD];
	mb_dmb();
	if (mb_net_req.state != 1)
		return;
	if (!mb_begin(&mb_net_req, cmd, sizeof(cmd)))
		return;
	size_t len = 0;
	int rc = netcmd_exec(cmd, mb_net_req.out, sizeof(mb_net_req.out), &len);
	mb_finish(&mb_net_req, rc, len);
	net_pub_update();
}
