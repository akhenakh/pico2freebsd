/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Inter-core mailboxes between the OS core (core 0) and the network core
 * (core 1). Data lives in shared SRAM; state transitions are ordered with a
 * DMB and the other core is nudged with SEV.
 */
#ifndef PICO2BSD_MAILBOX_H
#define PICO2BSD_MAILBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MB_MAX_CMD 256
#define MB_MAX_OUT 2048

struct mb_chan {
	volatile uint32_t state; /* 0 idle, 1 request, 2 busy, 3 reply */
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

extern struct mb_chan mb_shell_req; /* core 1 -> core 0: run shell command */
extern struct mb_chan mb_net_req;   /* core 0 -> core 1: run network command */
extern struct net_pub_state net_pub;

static inline void mb_dmb(void)
{
	__asm volatile("dmb" ::: "memory");
}

static inline void mb_sev(void)
{
	__asm volatile("sev" ::: "memory");
}

static inline bool mb_begin(struct mb_chan *c, char *cmd, size_t cap)
{
	mb_dmb();
	if (c->state != 1)
		return false;
	size_t n = 0;
	while (n + 1 < cap && c->in[n] != '\0') {
		cmd[n] = c->in[n];
		n++;
	}
	cmd[n] = '\0';
	mb_dmb();
	c->state = 2;
	mb_dmb();
	return true;
}

static inline void mb_finish(struct mb_chan *c, int result, size_t out_len)
{
	if (out_len >= MB_MAX_OUT)
		out_len = MB_MAX_OUT - 1;
	c->out[out_len] = '\0';
	c->out_len = (uint32_t)out_len;
	c->result = result;
	mb_dmb();
	c->state = 3;
	mb_dmb();
	mb_sev();
}

static inline bool mb_take(struct mb_chan *c, char *out, size_t cap,
    size_t *out_len, int *result)
{
	mb_dmb();
	if (c->state != 3)
		return false;
	size_t n = c->out_len;
	if (n >= MB_MAX_OUT)
		n = MB_MAX_OUT - 1;
	if (out != NULL) {
		size_t copy = n < cap - 1 ? n : cap - 1;
		for (size_t i = 0; i < copy; i++)
			out[i] = c->out[i];
		out[copy] = '\0';
		if (out_len != NULL)
			*out_len = copy;
	} else if (out_len != NULL) {
		*out_len = n;
	}
	if (result != NULL)
		*result = c->result;
	mb_dmb();
	c->state = 0;
	mb_dmb();
	mb_sev();
	return true;
}

static inline void mb_submit(struct mb_chan *c, const char *cmd)
{
	for (;;) {
		mb_dmb();
		if (c->state == 0)
			break;
		mb_sev();
	}
	size_t i = 0;
	while (i + 1 < MB_MAX_CMD && cmd[i] != '\0') {
		c->in[i] = cmd[i];
		i++;
	}
	c->in[i] = '\0';
	c->out_len = 0;
	mb_dmb();
	c->state = 1;
	mb_dmb();
	mb_sev();
}

#endif
