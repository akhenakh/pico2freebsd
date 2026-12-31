/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Single-user FreeBSD-style shell for the RP2350 port.
 */
#include "shell.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/dhcp.h"
#include "lwip/netif.h"

#include "freebsd_libkern.h"
#include "kernel.h"
#include "net.h"
#include "wifi.h"

#define SHELL_LINE_MAX 160
#define SHELL_PROMPT "pico2bsd# "

static char line_buf[SHELL_LINE_MAX];
static size_t line_len;
static bool last_was_cr;

static void shell_prompt(void)
{
	fputs(SHELL_PROMPT, stdout);
	fflush(stdout);
}

void shell_init(void)
{
	line_len = 0;
	last_was_cr = false;
	shell_prompt();
}

static char *next_token(char **cursor)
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

static void cmd_help(void)
{
	printf("Pico2BSD shell commands:\n"
	    "  help                      show this help\n"
	    "  uname [-a|-s|-n|-r|-m|-v] system identity\n"
	    "  dmesg                     kernel log\n"
	    "  sysctl [name]             kernel/hardware variables\n"
	    "  ifconfig [wlan0]          network interface status\n"
	    "  wifi [status|scan|join SSID [PASS]]\n"
	    "  dhcp [renew]              show or renew DHCP lease\n"
	    "  ping HOST [COUNT]         ICMP echo\n"
	    "  fetch URL / wget URL      HTTP/1.0 GET (http://host[:port]/path)\n"
	    "  hostname [NAME]           show or set hostname\n"
	    "  uptime                    kernel uptime\n"
	    "  reboot                    restart the board\n"
	    "  clear                     clear the terminal\n"
	    "  echo ARGS                 print arguments\n");
}

static void cmd_uname(int argc, char **argv)
{
	if (argc == 1) {
		printf("%s\n", PICO2BSD_OSNAME);
		return;
	}
	for (int i = 1; i < argc; i++) {
		const char *f = argv[i];
		if (f[0] != '-') {
			printf("%s\n", PICO2BSD_OSNAME);
			continue;
		}
		for (const char *p = f + 1; *p != '\0'; p++) {
			switch (*p) {
			case 'a':
				printf("%s %s %s %s %s\n", PICO2BSD_OSNAME,
				    kernel_hostname(), PICO2BSD_OSRELEASE,
				    PICO2BSD_BOOTVER, PICO2BSD_MACHINE);
				break;
			case 's':
				printf("%s\n", PICO2BSD_OSNAME);
				break;
			case 'n':
				printf("%s\n", kernel_hostname());
				break;
			case 'r':
				printf("%s\n", PICO2BSD_OSRELEASE);
				break;
			case 'v':
				printf("%s %s\n", PICO2BSD_BOOTVER,
				    PICO2BSD_MACHINE);
				break;
			case 'm':
				printf("%s\n", PICO2BSD_MACHINE);
				break;
			default:
				break;
			}
		}
	}
}

static void sysctl_print_all(void)
{
	uint8_t mac[6];
	int32_t rssi = 0;
	char macstr[18];

	wifi_get_mac(mac);
	snprintf(macstr, sizeof(macstr), "%02x:%02x:%02x:%02x:%02x:%02x",
	    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	printf("kern.ostype: %s\n", PICO2BSD_OSNAME);
	printf("kern.osrelease: %s\n", PICO2BSD_OSRELEASE);
	printf("kern.version: %s\n", kernel_version_string());
	printf("kern.hostname: %s\n", kernel_hostname());
	printf("hw.machine: %s\n", PICO2BSD_MACHINE);
	printf("hw.model: Raspberry Pi Pico 2 W (RP2350A)\n");
	printf("hw.ncpu: 2\n");
	printf("hw.physmem: 532480\n");
	printf("hw.flash: 4194304\n");
	printf("dev.wifi.mac: %s\n", macstr);
	if (wifi_rssi(&rssi) == 0)
		printf("dev.wifi.rssi: %ld\n", (long)rssi);
}

static void cmd_sysctl(int argc, char **argv)
{
	if (argc < 2) {
		sysctl_print_all();
		return;
	}
	for (int i = 1; i < argc; i++) {
		const char *k = argv[i];
		uint8_t mac[6];
		if (fbsd_strcmp(k, "kern.ostype") == 0)
			printf("%s\n", PICO2BSD_OSNAME);
		else if (fbsd_strcmp(k, "kern.osrelease") == 0)
			printf("%s\n", PICO2BSD_OSRELEASE);
		else if (fbsd_strcmp(k, "kern.version") == 0)
			printf("%s\n", kernel_version_string());
		else if (fbsd_strcmp(k, "kern.hostname") == 0)
			printf("%s\n", kernel_hostname());
		else if (fbsd_strcmp(k, "hw.machine") == 0)
			printf("%s\n", PICO2BSD_MACHINE);
		else if (fbsd_strcmp(k, "hw.ncpu") == 0)
			printf("2\n");
		else if (fbsd_strcmp(k, "hw.physmem") == 0)
			printf("532480\n");
		else if (fbsd_strcmp(k, "dev.wifi.mac") == 0) {
			wifi_get_mac(mac);
			printf("%02x:%02x:%02x:%02x:%02x:%02x\n",
			    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		} else
			printf("%s: unknown OID\n", k);
	}
}

static void cmd_ifconfig(int argc, char **argv)
{
	struct net_info info;
	int status = wifi_link_status_code();
	int32_t rssi = 0;

	(void)argc;
	(void)argv;
	net_info(&info);
	printf("wlan0: flags=%04x<UP%s,SIMPLEX,MULTICAST> mtu 1500\n",
	    0x8843, info.link_up ? ",RUNNING" : "");
	printf("\tether %02x:%02x:%02x:%02x:%02x:%02x\n",
	    info.mac[0], info.mac[1], info.mac[2],
	    info.mac[3], info.mac[4], info.mac[5]);
	if (info.have_ip)
		printf("\tinet %s netmask 0xffffff00 broadcast 10.0.2.255\n",
		    info.ip);
	else
		printf("\tinet 0.0.0.0 netmask 0xff000000\n");
	printf("\tgw %s\n", info.gw);
	printf("\tdhcp %s\n", info.dhcp_bound ? "bound" : "not bound");
	printf("\tstatus: %s\n", wifi_link_status_name(status));
	printf("\tssid \"%s\"\n", wifi_current_ssid());
	if (wifi_rssi(&rssi) == 0)
		printf("\trssi %ld dBm\n", (long)rssi);
}

static void cmd_wifi(int argc, char **argv)
{
	char *sub = argc >= 2 ? argv[1] : "status";

	if (fbsd_strcmp(sub, "scan") == 0) {
		struct wifi_scan_entry entries[WIFI_MAX_SCAN];
		int n = wifi_scan(entries, WIFI_MAX_SCAN);
		if (n < 0) {
			printf("wifi: scan failed (%d)\n", n);
			return;
		}
		printf("%-32s %-17s %4s %5s  %s\n",
		    "SSID", "BSSID", "CHAN", "RSSI", "AUTH");
		for (int i = 0; i < n; i++) {
			struct wifi_scan_entry *e = &entries[i];
			printf("%-32s %02x:%02x:%02x:%02x:%02x:%02x %4u %5d  %s\n",
			    e->ssid, e->bssid[0], e->bssid[1], e->bssid[2],
			    e->bssid[3], e->bssid[4], e->bssid[5],
			    (unsigned)e->channel, (int)e->rssi,
			    auth_name(e->auth_mode));
		}
		printf("wifi: %d network%s found\n", n, n == 1 ? "" : "s");
		return;
	}
	if (fbsd_strcmp(sub, "join") == 0) {
		if (argc < 3) {
			printf("usage: wifi join SSID [PASSWORD]\n");
			return;
		}
		const char *ssid = argv[2];
		const char *pass = argc >= 4 ? argv[3] : "";
		int rc = wifi_join(ssid, pass, 15000);
		if (rc != 0) {
			printf("wifi: join failed (%d: %s)\n", rc,
			    wifi_link_status_name(wifi_link_status_code()));
			return;
		}
		struct net_info info;
		net_info(&info);
		printf("wifi: connected to \"%s\", ip %s\n", ssid, info.ip);
		return;
	}
	if (fbsd_strcmp(sub, "status") == 0 || fbsd_strcmp(sub, "list") == 0) {
		struct net_info info;
		int status = wifi_link_status_code();
		int32_t rssi = 0;
		net_info(&info);
		printf("wifi: ssid=\"%s\" link=%s ip=%s\n",
		    wifi_current_ssid(), wifi_link_status_name(status),
		    info.ip);
		if (wifi_rssi(&rssi) == 0)
			printf("wifi: rssi=%ld dBm\n", (long)rssi);
		return;
	}
	printf("usage: wifi [status|scan|join SSID [PASSWORD]]\n");
}

static void cmd_dhcp(int argc, char **argv)
{
	struct netif *nif = wifi_netif();

	if (argc >= 2 && fbsd_strcmp(argv[1], "renew") == 0) {
		if (wifi_link_status_code() < CYW43_LINK_JOIN) {
			printf("dhcp: wlan0 is not associated\n");
			return;
		}
		cyw43_arch_lwip_begin();
		dhcp_start(nif);
		cyw43_arch_lwip_end();
		uint32_t start = to_ms_since_boot(get_absolute_time());
		while (!dhcp_supplied_address(nif)) {
			cyw43_arch_poll();
			if (to_ms_since_boot(get_absolute_time()) - start > 10000)
				break;
			sleep_ms(5);
		}
	}
	struct net_info info;
	net_info(&info);
	printf("dhcp: %s ip=%s mask=%s gw=%s\n",
	    info.dhcp_bound ? "bound" : "not bound",
	    info.ip, info.mask, info.gw);
}

static void cmd_fetch(const char *url)
{
	static char response[2048];
	char err[64];
	size_t len = 0;

	int rc = net_http_get(url, response, sizeof(response), &len, err,
	    sizeof(err));
	if (rc != 0) {
		printf("fetch: %s\n", err[0] != '\0' ? err : "failed");
		return;
	}
	fwrite(response, 1, len, stdout);
	if (len == 0 || response[len - 1] != '\n')
		putchar('\n');
	printf("fetch: received %u bytes\n", (unsigned)len);
	fflush(stdout);
}

static void cmd_echo(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		printf("%s%s", argv[i], i + 1 < argc ? " " : "");
	putchar('\n');
}

static void execute_line(char *line)
{
	char *cursor = line;
	char *argv[12];
	int argc = 0;

	while (argc < (int)(sizeof(argv) / sizeof(argv[0]))) {
		char *tok = next_token(&cursor);
		if (tok == NULL)
			break;
		argv[argc++] = tok;
	}
	if (argc == 0)
		return;

	const char *cmd = argv[0];
	if (fbsd_strcmp(cmd, "help") == 0)
		cmd_help();
	else if (fbsd_strcmp(cmd, "uname") == 0)
		cmd_uname(argc, argv);
	else if (fbsd_strcmp(cmd, "dmesg") == 0)
		klog_dump();
	else if (fbsd_strcmp(cmd, "sysctl") == 0)
		cmd_sysctl(argc, argv);
	else if (fbsd_strcmp(cmd, "ifconfig") == 0)
		cmd_ifconfig(argc, argv);
	else if (fbsd_strcmp(cmd, "wifi") == 0)
		cmd_wifi(argc, argv);
	else if (fbsd_strcmp(cmd, "dhcp") == 0)
		cmd_dhcp(argc, argv);
	else if (fbsd_strcmp(cmd, "ping") == 0) {
		if (argc < 2)
			printf("usage: ping HOST [COUNT]\n");
		else
			net_ping(argv[1], argc >= 3 ? atoi(argv[2]) : 4);
	} else if (fbsd_strcmp(cmd, "fetch") == 0 ||
	    fbsd_strcmp(cmd, "wget") == 0) {
		if (argc < 2)
			printf("usage: fetch URL\n");
		else
			cmd_fetch(argv[1]);
	} else if (fbsd_strcmp(cmd, "hostname") == 0) {
		if (argc >= 2)
			kernel_set_hostname(argv[1]);
		printf("%s\n", kernel_hostname());
	} else if (fbsd_strcmp(cmd, "uptime") == 0) {
		uint32_t ms = kernel_uptime_ms();
		printf("up %lu.%02lu seconds\n", (unsigned long)(ms / 1000),
		    (unsigned long)((ms % 1000) / 10));
	} else if (fbsd_strcmp(cmd, "reboot") == 0) {
		kernel_reboot();
	} else if (fbsd_strcmp(cmd, "clear") == 0) {
		printf("\033[2J\033[H");
	} else if (fbsd_strcmp(cmd, "echo") == 0) {
		cmd_echo(argc, argv);
	} else if (fbsd_strcmp(cmd, "version") == 0) {
		printf("%s\n", kernel_version_string());
	} else {
		char shown[64];
		fbsd_strlcpy(shown, cmd, sizeof(shown));
		printf("%s: command not found\n", shown);
	}
	fflush(stdout);
}

static void handle_line(void)
{
	putchar('\n');
	line_buf[line_len] = '\0';
	if (line_len > 0)
		execute_line(line_buf);
	line_len = 0;
	shell_prompt();
}

void shell_poll(void)
{
	for (;;) {
		int c = getchar_timeout_us(0);
		if (c == PICO_ERROR_TIMEOUT)
			break;
		if (c == '\n' && last_was_cr) {
			last_was_cr = false;
			continue;
		}
		last_was_cr = (c == '\r');
		if (c == '\r' || c == '\n') {
			handle_line();
			continue;
		}
		if (c == 0x7f || c == '\b') {
			if (line_len > 0) {
				line_len--;
				fputs("\b \b", stdout);
				fflush(stdout);
			}
			continue;
		}
		if (c >= 0x20 && c < 0x7f && line_len < SHELL_LINE_MAX - 1) {
			line_buf[line_len++] = (char)c;
			putchar(c);
			fflush(stdout);
		}
	}
}
