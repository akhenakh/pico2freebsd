/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 shell command engine shared by the kernel SSH-2 daemon and
 * the interactive /dev/console shell.  Commands run in kernel context over
 * the real FreeBSD VFS and network stack.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/ucred.h>
#include <sys/uio.h>

#include <netinet/in.h>

#include "shell.h"

extern void rp_eth_poll(void);
extern int rp_eth_link_up(void);
extern const char *rp_eth_ssid(void);
extern void rp_eth_get_mac(uint8_t mac[6]);
extern uint32_t rp_eth_get_ip(void);
extern uint32_t rp_eth_get_mask(void);
extern uint32_t rp_eth_get_gateway(void);
extern uint32_t rp_eth_get_dns(void);
extern int rp_eth_dhcp_configured(void);
extern int rp_vfs_read_file(const char *path, char *out, size_t cap);
extern int rp_vfs_list_dir(const char *path, char *out, size_t cap);
extern int rp_vfs_write_file(const char *path, const char *data, size_t len);
extern int rp_vfs_mkdir(const char *path);
extern int rp_vfs_unlink(const char *path);
extern int rp_vfs_rename(const char *from, const char *to);
extern int rp_vfs_df(char *out, size_t cap);
extern int rp_eth_route_add(uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_eth_route_del(uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_dns_resolve(const char *name, char *out, size_t cap);
extern int tcp_sendspace, tcp_recvspace;
extern int rp_sched_list_threads(char *buf, size_t cap);
extern uint32_t rp_vm_total_pages(void);
extern uint32_t rp_vm_free_pages(void);
extern uint32_t rp_eth_get_lease(void);
extern int rp_eth_arp_dump(char *out, size_t cap);
extern int rp_eth_route_dump(char *out, size_t cap);
extern int rp_eth_stats_dump(char *out, size_t cap);
extern int rp_eth_ntp_query(char *out, size_t cap);
extern int rp_console_dmesg(char *out, size_t cap);
extern void rp_usb_cdc_stats(uint32_t *tx, uint32_t *tx_drop, uint32_t *rx,
    int *configured);
extern int rp_vfs_trace_dump(char *out, size_t cap);
extern volatile uint32_t rp2350_systick_ticks;
extern volatile uint32_t rp2350_hardclock_ticks;
extern volatile uint32_t rp2350_softclock_runs;
extern volatile uint32_t rp2350_preempts;
extern volatile uint32_t rp2350_preempt_pending;
extern int bootverbose;
extern int hz;

static void
shell_out_append(char *out, size_t cap, size_t *len, const char *s)
{
	while (*s != '\0' && *len + 1 < cap)
		out[(*len)++] = *s++;
	if (cap > 0)
		out[*len < cap ? *len : cap - 1] = '\0';
}

static int
shell_parse_ipv4(const char *s, uint32_t *out, const char **endp)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < 4; i++) {
		unsigned oct = 0;
		int digits = 0;

		while (*s >= '0' && *s <= '9') {
			oct = oct * 10 + (unsigned)(*s - '0');
			if (oct > 255)
				return (-1);
			digits++;
			s++;
		}
		if (digits == 0)
			return (-1);
		v = (v << 8) | oct;
		if (i < 3) {
			if (*s != '.')
				return (-1);
			s++;
		}
	}
	if (endp != NULL)
		*endp = s;
	*out = v;
	return (0);
}

static int
shell_parse_dest(const char *s, uint32_t *net, uint32_t *mask,
    const char **endp)
{
	const char *p;
	uint32_t addr;
	int plen = 32;

	if (strncmp(s, "default", 7) == 0 &&
	    (s[7] == '\0' || s[7] == ' ' || s[7] == '\t')) {
		*net = 0;
		*mask = 0;
		if (endp != NULL)
			*endp = s + 7;
		return (0);
	}
	if (shell_parse_ipv4(s, &addr, &p) != 0)
		return (-1);
	if (*p == '/') {
		p++;
		plen = 0;
		if (*p < '0' || *p > '9')
			return (-1);
		while (*p >= '0' && *p <= '9') {
			plen = plen * 10 + (*p - '0');
			if (plen > 32)
				return (-1);
			p++;
		}
	}
	*mask = plen == 0 ? 0 : (0xffffffffu << (32 - plen));
	*net = addr & *mask;
	if (endp != NULL)
		*endp = p;
	return (0);
}

static int
shell_one(struct rp_shell_ctx *ctx, const char *cmd, char *out,
    size_t cap, size_t *out_len)
{
	size_t len = 0;

	if (cap > 0)
		out[0] = '\0';
	if (cmd[0] == '\0') {
		*out_len = 0;
		return (0);
	}
	if (strcmp(cmd, "uname") == 0 || strcmp(cmd, "uname -a") == 0) {
		shell_out_append(out, cap, &len,
		    "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm\n");
		shell_out_append(out, cap, &len,
		    "core0=FreeBSD kernel+SSH core1=CYW43439 raw bridge\n");
	} else if (strncmp(cmd, "cat ", 4) == 0) {
		char *path = ctx->path;
		int n = rp_vfs_read_file(cmd + 4, out, cap);
		strlcpy(path, cmd + 4, sizeof(ctx->path));
		if (n < 0) {
			shell_out_append(out, cap, &len, "cat: ");
			shell_out_append(out, cap, &len, path);
			shell_out_append(out, cap, &len,
			    ": No such file or directory\n");
		} else {
			len = (size_t)n;
		}
	} else if (strcmp(cmd, "ls") == 0 || strncmp(cmd, "ls ", 3) == 0) {
		const char *path = strcmp(cmd, "ls") == 0 ? "/" : cmd + 3;
		int n = rp_vfs_list_dir(path, out, cap);
		if (n < 0) {
			shell_out_append(out, cap, &len, "ls: ");
			shell_out_append(out, cap, &len, path);
			shell_out_append(out, cap, &len, ": No such file or directory\n");
		} else {
			len = (size_t)n;
		}
	} else if (strcmp(cmd, "ps") == 0) {
		int n = rp_sched_list_threads(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "vmstat") == 0) {
		snprintf(out, cap,
		    "pages total=%u free=%u\n"
		    "clock systick=%u hardclock=%u softclock=%u pendsv=%u preempts=%u pending=%u\n",
		    (unsigned)rp_vm_total_pages(),
		    (unsigned)rp_vm_free_pages(),
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_hardclock_ticks,
		    (unsigned)rp2350_softclock_runs,
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_preempts,
		    (unsigned)rp2350_preempt_pending);
		len = strlen(out);
	} else if (strcmp(cmd, "arp") == 0) {
		int n = rp_eth_arp_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "route") == 0) {
		int n = rp_eth_route_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "route add ", 10) == 0 ||
	    strncmp(cmd, "route del ", 10) == 0) {
		const char *p = cmd + 10;
		const char *next;
		uint32_t net, mask, gw = 0;
		int adding = cmd[6] == 'a';
		int rc;

		while (*p == ' ')
			p++;
		if (shell_parse_dest(p, &net, &mask, &next) != 0) {
			shell_out_append(out, cap, &len, "route: bad destination\n");
			*out_len = len;
			return (1);
		}
		p = next;
		while (*p == ' ')
			p++;
		if (*p != '\0') {
			if (shell_parse_ipv4(p, &gw, &next) != 0 ||
			    *next != '\0') {
				shell_out_append(out, cap, &len, "route: bad gateway\n");
				*out_len = len;
				return (1);
			}
		} else if (!adding) {
			gw = rp_eth_get_gateway();
		}
		if (adding && gw == 0) {
			shell_out_append(out, cap, &len, "route: missing gateway\n");
			*out_len = len;
			return (1);
		}
		rc = adding ? rp_eth_route_add(net, mask, gw) :
		    rp_eth_route_del(net, mask, gw);
		if (rc != 0) {
			shell_out_append(out, cap, &len, "route: operation failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strcmp(cmd, "netstat") == 0) {
		int n = rp_eth_stats_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "ntp") == 0) {
		int n = rp_eth_ntp_query(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "dns ", 4) == 0 ||
	    strncmp(cmd, "nslookup ", 9) == 0) {
		const char *arg = cmd + (cmd[0] == 'd' ? 4 : 9);
		int n;

		while (*arg == ' ')
			arg++;
		n = rp_dns_resolve(arg, out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "sysctl") == 0) {
		snprintf(out, cap,
		    "kern.osrelease=15.2-RELEASE-p0\n"
		    "hw.machine=arm\n"
		    "hw.ncpu=1\n"
		    "kern.hz=%d\n"
		    "vm.stats.vm.v_page_count=%u\n"
		    "vm.stats.vm.v_free_count=%u\n"
		    "kern.systick=%u\n"
		    "kern.hardclock=%u\n"
		    "kern.softclock=%u\n"
		    "kern.preempts=%u\n"
		    "kern.preempt_pending=%u\n"
		    "kern.bootverbose=%d\n"
		    "kern.unprivileged_userland=1\n"
		    "hw.mpu=on\n"
		    "net.inet.ip.forwarding=0\n"
		    "net.inet.tcp.sendspace=%d\n"
		    "net.inet.tcp.recvspace=%d\n",
		    hz, (unsigned)rp_vm_total_pages(),
		    (unsigned)rp_vm_free_pages(),
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_hardclock_ticks,
		    (unsigned)rp2350_softclock_runs,
		    (unsigned)rp2350_preempts,
		    (unsigned)rp2350_preempt_pending,
		    bootverbose, tcp_sendspace, tcp_recvspace);
		len = strlen(out);
	} else if (strcmp(cmd, "verbose") == 0) {
		bootverbose = bootverbose ? 0 : 1;
		snprintf(out, cap, "kern.bootverbose=%d\n", bootverbose);
		len = strlen(out);
	} else if (strcmp(cmd, "usb") == 0) {
		uint32_t tx, drop, rx;
		int configured;

		rp_usb_cdc_stats(&tx, &drop, &rx, &configured);
		snprintf(out, cap,
		    "usb: cdc-acm configured=%d tx=%u rx=%u dropped=%u\n",
		    configured, (unsigned)tx, (unsigned)rx,
		    (unsigned)drop);
		len = strlen(out);
	} else if (strcmp(cmd, "dmesg") == 0) {
		int n = rp_console_dmesg(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "trace") == 0) {
		int n = rp_vfs_trace_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "labs") == 0) {
		snprintf(out, cap,
		    "Teaching labs:\n"
		    "  labs -> uname/ps/sysctl/vmstat/ifconfig/route/arp/netstat/ntp/dns/usb\n"
		    "  dmesg/trace/verbose -> boot log, syscall trace, SYSINIT verbose switch\n"
		    "  cat, ls, mkdir, rm, mv, df, echo > -> FreeBSD VFS syscalls\n"
		    "  userland: unprivileged PSP + MPU + copyin checks\n"
		    "  source map: freebsd/TEACHING.md\n");
		len = strlen(out);
	} else if (strcmp(cmd, "pwd") == 0) {
		shell_out_append(out, cap, &len, "/\n");
	} else if (strcmp(cmd, "whoami") == 0) {
		shell_out_append(out, cap, &len, "root\n");
	} else if (strcmp(cmd, "help") == 0) {
		shell_out_append(out, cap, &len,
		    "FreeBSD/RP2350 shell: uname, cat PATH, ls [PATH], "
		    "mkdir PATH, rm PATH, mv FROM TO, echo TEXT [> PATH], df, "
		    "pwd, whoami, ifconfig [-a|lo0|et0], ps, vmstat, sysctl, "
		    "arp, route [add|del], netstat, ntp, dns NAME, usb, "
		    "verbose, dmesg, trace, labs\n");
	} else if (strncmp(cmd, "mkdir ", 6) == 0) {
		int rc = rp_vfs_mkdir(cmd + 6);
		if (rc != 0) {
			shell_out_append(out, cap, &len, "mkdir: failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strncmp(cmd, "rm ", 3) == 0) {
		int rc = rp_vfs_unlink(cmd + 3);
		if (rc != 0) {
			shell_out_append(out, cap, &len, "rm: ");
			shell_out_append(out, cap, &len, cmd + 3);
			shell_out_append(out, cap, &len, ": failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strncmp(cmd, "mv ", 3) == 0) {
		const char *from = cmd + 3;
		const char *sp = strchr(from, ' ');
		char frombuf[128];
		size_t flen;
		int rc;

		if (sp == NULL) {
			shell_out_append(out, cap, &len, "mv: need FROM TO\n");
			*out_len = len;
			return (1);
		}
		flen = (size_t)(sp - from);
		if (flen == 0 || flen >= sizeof(frombuf)) {
			shell_out_append(out, cap, &len, "mv: bad path\n");
			*out_len = len;
			return (1);
		}
		memcpy(frombuf, from, flen);
		frombuf[flen] = '\0';
		while (*sp == ' ')
			sp++;
		rc = rp_vfs_rename(frombuf, sp);
		if (rc != 0) {
			shell_out_append(out, cap, &len, "mv: failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strcmp(cmd, "df") == 0 || strcmp(cmd, "statfs") == 0) {
		int n = rp_vfs_df(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "echo ", 5) == 0) {
		const char *arg = cmd + 5;
		const char *gt = strchr(arg, '>');
		if (gt == NULL) {
			shell_out_append(out, cap, &len, arg);
			shell_out_append(out, cap, &len, "\n");
		} else {
			char *data = ctx->data;
			char *path = ctx->path;
			size_t dlen, plen;
			const char *p = gt + 1;
			const char *dend = gt;
			int rc;
			while (dend > arg && (dend[-1] == ' ' || dend[-1] == '\t'))
				dend--;
			dlen = (size_t)(dend - arg);
			if (dlen >= sizeof(ctx->data))
				dlen = sizeof(ctx->data) - 1;
			memcpy(data, arg, dlen);
			data[dlen] = '\n';
			dlen++;
			while (*p == ' ' || *p == '\t')
				p++;
			plen = strlen(p);
			if (plen == 0 || plen >= sizeof(ctx->path)) {
				shell_out_append(out, cap, &len, "echo: bad path\n");
				*out_len = len;
				return (1);
			}
			memcpy(path, p, plen + 1);
			rc = rp_vfs_write_file(path, data, dlen);
			if (rc != 0) {
				shell_out_append(out, cap, &len, "echo: write failed\n");
				*out_len = len;
				return (1);
			}
		}
	} else if (strcmp(cmd, "ifconfig lo0") == 0) {
		shell_out_append(out, cap, &len,
		    "lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST> mtu 16384\n"
		    "\tinet 127.0.0.1 netmask 0xff000000\n");
	} else if (strcmp(cmd, "ifconfig") == 0 ||
	    strcmp(cmd, "ifconfig -a") == 0 ||
	    strcmp(cmd, "ifconfig et0") == 0) {
		uint8_t mac[6];
		char *line = ctx->line2;
		uint32_t ip, mask, gw, dns, bcast;
		rp_eth_get_mac(mac);
		ip = rp_eth_get_ip();
		mask = rp_eth_get_mask();
		gw = rp_eth_get_gateway();
		dns = rp_eth_get_dns();
		bcast = (ip & mask) | (mask ^ 0xffffffffu);
		snprintf(line, sizeof(ctx->line2),
		    "et0: flags=8843<UP,BROADCAST,RUNNING,MULTICAST> mtu 1500\n"
		    "\tether %02x:%02x:%02x:%02x:%02x:%02x\n"
		    "\tinet %u.%u.%u.%u netmask 0x%08x broadcast %u.%u.%u.%u\n"
		    "\tgw %u.%u.%u.%u dns %u.%u.%u.%u\n"
		    "\tstatus: %s ssid \"%s\" dhcp %s\n",
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
		    (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff,
		    ip & 0xff, (unsigned)mask,
		    (bcast >> 24) & 0xff, (bcast >> 16) & 0xff,
		    (bcast >> 8) & 0xff, bcast & 0xff,
		    (gw >> 24) & 0xff, (gw >> 16) & 0xff, (gw >> 8) & 0xff,
		    gw & 0xff, (dns >> 24) & 0xff, (dns >> 16) & 0xff,
		    (dns >> 8) & 0xff, dns & 0xff,
		    rp_eth_link_up() ? "up" : "down", rp_eth_ssid(),
		    rp_eth_dhcp_configured() ? "leased" : "pending");
		shell_out_append(out, cap, &len, line);
		if (strcmp(cmd, "ifconfig et0") != 0)
			shell_out_append(out, cap, &len,
			    "lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST> "
			    "mtu 16384\n\tinet 127.0.0.1 netmask 0xff000000\n");
	} else {
		shell_out_append(out, cap, &len, "sh: ");
		shell_out_append(out, cap, &len, cmd);
		shell_out_append(out, cap, &len, ": command not found\n");
		*out_len = len;
		return (127);
	}
	*out_len = len;
	return (0);
}

int
rp_shell_exec(struct rp_shell_ctx *ctx, const char *cmd, char *out,
    size_t cap, size_t *out_len)
{
	const char *cursor = cmd;
	size_t total = 0;
	int result = 0;
	char discard[1];

	if (cap > 0)
		out[0] = '\0';
	while (cursor != NULL) {
		const char *semi = strchr(cursor, ';');
		size_t n = semi != NULL ? (size_t)(semi - cursor) :
		    strlen(cursor);
		size_t avail, one_len = 0;
		int rc;

		if (n >= sizeof(ctx->one))
			n = sizeof(ctx->one) - 1;
		memcpy(ctx->one, cursor, n);
		ctx->one[n] = '\0';
		{
			char *c = ctx->one;
			size_t cl;

			while (*c == ' ' || *c == '\t')
				c++;
			cl = strlen(c);
			while (cl > 0 && (c[cl - 1] == ' ' ||
			    c[cl - 1] == '\t'))
				c[--cl] = '\0';
			avail = cap > total ? cap - total : 0;
			if (avail > 0)
				rc = shell_one(ctx, c, out + total, avail,
				    &one_len);
			else
				rc = shell_one(ctx, c, discard, 0, &one_len);
			if (avail > 0) {
				if (one_len >= avail)
					one_len = avail - 1;
				total += one_len;
			}
		}
		if (rc != 0)
			result = rc;
		cursor = semi != NULL ? semi + 1 : NULL;
	}
	if (out_len != NULL)
		*out_len = total;
	return (result);
}
