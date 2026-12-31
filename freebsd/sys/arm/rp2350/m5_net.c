/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Milestone M5: core 0 (FreeBSD) mailbox client to the CYW43439/lwIP/SSH
 * network stack running on core 1 in the Pico SDK image.  The two cores share
 * only the mailbox SRAM structures defined by src/mailbox.h; their addresses
 * are generated at build time into m5_mailbox_addrs.h.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kthread.h>

#include "m5_mailbox_addrs.h"

#define MB_MAX_CMD 256
#define MB_MAX_OUT 2048

struct mb_chan {
	volatile uint32_t state;
	volatile int32_t result;
	volatile uint32_t out_len;
	char in[MB_MAX_CMD];
	char out[MB_MAX_OUT];
};

struct net_pub_state {
	volatile uint32_t ready;
	volatile uint32_t link;
	volatile int32_t rssi;
	volatile uint32_t dhcp_bound;
	uint8_t mac[6];
	char ssid[33];
	char ip[16];
	char mask[16];
	char gw[16];
};

static struct mb_chan * const rp_mb_shell =
    (struct mb_chan *)(uintptr_t)RP_MB_SHELL_ADDR;
static struct mb_chan * const rp_mb_net =
    (struct mb_chan *)(uintptr_t)RP_MB_NET_ADDR;
static struct net_pub_state * const rp_net_pub =
    (struct net_pub_state *)(uintptr_t)RP_NET_PUB_ADDR;

static inline void
rp_mb_dmb(void)
{
	__asm __volatile("dmb" ::: "memory");
}

static inline void
rp_mb_sev(void)
{
	__asm __volatile("sev" ::: "memory");
}

static void
rp_out_append(char *out, size_t cap, size_t *len, const char *s)
{
	while (*s != '\0' && *len + 1 < cap)
		out[(*len)++] = *s++;
	out[*len] = '\0';
}

static void
rp_mb_submit(struct mb_chan *c, const char *cmd)
{
	size_t i = 0;

	rp_mb_dmb();
	while (c->state != 0) {
		rp_mb_sev();
		DELAY(100);
		rp_mb_dmb();
	}
	while (i + 1 < MB_MAX_CMD && cmd[i] != '\0') {
		c->in[i] = cmd[i];
		i++;
	}
	c->in[i] = '\0';
	c->out_len = 0;
	rp_mb_dmb();
	c->state = 1;
	rp_mb_dmb();
	rp_mb_sev();
}

static int
rp_mb_take(struct mb_chan *c, char *out, size_t cap, size_t *out_len,
    int *result)
{
	size_t n, copy, i;

	rp_mb_dmb();
	if (c->state != 3)
		return (0);
	n = c->out_len;
	if (n >= MB_MAX_OUT)
		n = MB_MAX_OUT - 1;
	copy = n < cap - 1 ? n : cap - 1;
	for (i = 0; i < copy; i++)
		out[i] = c->out[i];
	out[copy] = '\0';
	if (out_len != NULL)
		*out_len = copy;
	if (result != NULL)
		*result = c->result;
	rp_mb_dmb();
	c->state = 0;
	rp_mb_dmb();
	rp_mb_sev();
	return (1);
}

static int
rp_m5_net_rpc(const char *cmd, char *out, size_t cap, size_t *out_len)
{
	uint64_t deadline;
	int rc = 1;

	rp_mb_submit(rp_mb_net, cmd);
	deadline = 0;
	for (;;) {
		if (rp_mb_take(rp_mb_net, out, cap, out_len, &rc))
			return (rc);
		/* ~20 s of 1 MHz timer polling */
		if (++deadline > 200000)
			break;
		DELAY(100);
	}
	if (cap > 0)
		out[0] = '\0';
	if (out_len != NULL)
		*out_len = 0;
	return (1);
}

static int
rp_m5_shell_one(const char *cmd, char *out, size_t cap, size_t *out_len)
{
	size_t len = 0;

	out[0] = '\0';
	if (cmd[0] == '\0') {
		*out_len = 0;
		return (0);
	}
	if (strcmp(cmd, "uname") == 0 || strcmp(cmd, "uname -a") == 0) {
		rp_out_append(out, cap, &len,
		    "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm\n");
		rp_out_append(out, cap, &len,
		    "core0=FreeBSD kernel core1=CYW43439+lwIP+SSH (M5)\n");
	} else if (strncmp(cmd, "cat ", 4) == 0) {
		char path[128];
		strlcpy(path, cmd + 4, sizeof(path));
		int n = rp_m4_read_file(path, out, cap);
		if (n < 0) {
			rp_out_append(out, cap, &len, "cat: ");
			rp_out_append(out, cap, &len, path);
			rp_out_append(out, cap, &len, ": No such file or directory\n");
		} else {
			len = (size_t)n;
		}
	} else if (strcmp(cmd, "ls") == 0 || strcmp(cmd, "ls /") == 0) {
		int n = rp_m4_list_dir("/", out, cap);
		if (n < 0)
			rp_out_append(out, cap, &len, "ls: failed\n");
		else
			len = (size_t)n;
	} else if (strcmp(cmd, "pwd") == 0) {
		rp_out_append(out, cap, &len, "/\n");
	} else if (strcmp(cmd, "whoami") == 0) {
		rp_out_append(out, cap, &len, "root\n");
	} else if (strcmp(cmd, "help") == 0) {
		rp_out_append(out, cap, &len,
		    "FreeBSD/RP2350 M5 shell: uname, cat PATH, ls, pwd, "
		    "echo, whoami, ifconfig, wifi, dhcp, ping HOST N, "
		    "fetch URL (network commands run on core 1)\n");
	} else if (strncmp(cmd, "echo ", 5) == 0) {
		rp_out_append(out, cap, &len, cmd + 5);
		rp_out_append(out, cap, &len, "\n");
	} else if (strcmp(cmd, "ifconfig") == 0 ||
	    strcmp(cmd, "ifconfig wlan0") == 0 ||
	    strncmp(cmd, "wifi", 4) == 0 ||
	    strncmp(cmd, "dhcp", 4) == 0 ||
	    strncmp(cmd, "ping ", 5) == 0 ||
	    strncmp(cmd, "fetch ", 6) == 0 ||
	    strncmp(cmd, "wget ", 5) == 0) {
		return (rp_m5_net_rpc(cmd, out, cap, out_len));
	} else {
		rp_out_append(out, cap, &len, "sh: ");
		rp_out_append(out, cap, &len, cmd);
		rp_out_append(out, cap, &len, ": command not found\n");
		*out_len = len;
		return (127);
	}
	*out_len = len;
	return (0);
}

static char rp_m5_cmd[MB_MAX_CMD];
static char rp_m5_one[MB_MAX_OUT];

static int
rp_m5_shell_exec(const char *line, char *out, size_t cap, size_t *out_len)
{
	const char *cursor = line;
	size_t total = 0;
	int result = 0;

	if (cap > 0)
		out[0] = '\0';
	while (cursor != NULL) {
		const char *semi = strchr(cursor, ';');
		size_t n = semi != NULL ? (size_t)(semi - cursor) :
		    strlen(cursor);
		size_t one_len = 0;
		int rc;

		if (n >= sizeof(rp_m5_cmd))
			n = sizeof(rp_m5_cmd) - 1;
		memcpy(rp_m5_cmd, cursor, n);
		rp_m5_cmd[n] = '\0';
		/* trim whitespace */
		char *c = rp_m5_cmd;
		while (*c == ' ' || *c == '\t')
			c++;
		size_t cl = strlen(c);
		while (cl > 0 && (c[cl - 1] == ' ' || c[cl - 1] == '\t'))
			c[--cl] = '\0';
		rc = rp_m5_shell_one(c, rp_m5_one, sizeof(rp_m5_one), &one_len);
		if (one_len > 0 && total + one_len + 1 < cap) {
			memcpy(out + total, rp_m5_one, one_len);
			total += one_len;
			out[total] = '\0';
		}
		if (rc != 0)
			result = rc;
		cursor = semi != NULL ? semi + 1 : NULL;
	}
	*out_len = total;
	return (result);
}

static void
rp_m5_service_shell(void)
{
	char cmd[MB_MAX_CMD];
	char out[MB_MAX_OUT];
	size_t len = 0;
	int rc = 0, i;

	rp_mb_dmb();
	if (rp_mb_shell->state != 1)
		return;
	if (rp_mb_shell->state != 1)
		return;
	for (i = 0; i + 1 < (int)sizeof(cmd) && rp_mb_shell->in[i] != '\0'; i++)
		cmd[i] = rp_mb_shell->in[i];
	cmd[i] = '\0';
	rp_mb_dmb();
	rp_mb_shell->state = 2;
	rp_mb_dmb();
	rc = rp_m5_shell_exec(cmd, out, sizeof(out), &len);
	if (len >= MB_MAX_OUT)
		len = MB_MAX_OUT - 1;
	out[len] = '\0';
	for (i = 0; i < (int)len; i++)
		rp_mb_shell->out[i] = out[i];
	rp_mb_shell->out[len] = '\0';
	rp_mb_shell->out_len = (uint32_t)len;
	rp_mb_shell->result = rc;
	rp_mb_dmb();
	rp_mb_shell->state = 3;
	rp_mb_dmb();
	rp_mb_sev();
}

static void
rp_m5_thread(void *arg __unused)
{
	rp_mb_dmb();
	printf("rp2350: M5 mailbox service ready (core1 ready=%u ip=%s ssid=%s)\n",
	    (unsigned)rp_net_pub->ready, rp_net_pub->ip, rp_net_pub->ssid);
	for (;;) {
		rp_m5_service_shell();
		tsleep(&rp_mb_shell, PNOLOCK, "m5srv", 1);
	}
}

static void
rp_m5_start(void *dummy __unused)
{
	if (kthread_add(rp_m5_thread, NULL, NULL, NULL, 0, 0, "m5net") != 0)
		panic("M5: kthread_add failed");
}
SYSINIT(rp2350_m5_start, SI_SUB_LAST, SI_ORDER_FOURTH, rp_m5_start, NULL);
