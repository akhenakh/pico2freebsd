/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * lwIP network services for the RP2350 port.
 */
#include "net.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/icmp.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"

#include "kernel.h"
#include "wifi.h"

static uint32_t now_ms(void)
{
	return to_ms_since_boot(get_absolute_time());
}

static void net_pump(uint32_t ms)
{
	cyw43_arch_poll();
	if (ms > 0)
		sleep_ms(ms);
}

void net_init(void)
{
	/* lwIP is initialised by cyw43_arch_init(); nothing extra to do. */
}

void net_info(struct net_info *info)
{
	struct netif *nif = wifi_netif();

	memset(info, 0, sizeof(*info));
	wifi_get_mac(info->mac);
	ip4addr_ntoa_r(netif_ip4_addr(nif), info->ip, sizeof(info->ip));
	ip4addr_ntoa_r(netif_ip4_netmask(nif), info->mask, sizeof(info->mask));
	ip4addr_ntoa_r(netif_ip4_gw(nif), info->gw, sizeof(info->gw));
	info->up = netif_is_up(nif);
	info->link_up = netif_is_link_up(nif);
	info->dhcp_bound = dhcp_supplied_address(nif) != 0;
	info->have_ip = netif_ip4_addr(nif)->addr != 0;
}

/* ---- DNS ---- */

struct dns_request {
	ip_addr_t addr;
	bool done;
	bool ok;
};

static void dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg)
{
	struct dns_request *req = arg;

	if (ipaddr != NULL) {
		req->addr = *ipaddr;
		req->ok = true;
	}
	req->done = true;
}

static int resolve_addr(const char *host, ip_addr_t *out, uint32_t timeout_ms)
{
	struct dns_request req;
	ip_addr_t literal;
	err_t er;

	if (host == NULL || host[0] == '\0')
		return -1;
	memset(&req, 0, sizeof(req));

	/* lwIP's resolver accepts numeric addresses too. */
	cyw43_arch_lwip_begin();
	if (ipaddr_aton(host, &literal)) {
		req.addr = literal;
		req.ok = true;
		req.done = true;
		er = ERR_OK;
	} else {
		er = dns_gethostbyname(host, &req.addr, dns_cb, &req);
		if (er == ERR_OK) {
			req.ok = true;
			req.done = true;
		}
	}
	cyw43_arch_lwip_end();

	if (er != ERR_OK && er != ERR_INPROGRESS)
		return -1;
	uint32_t start = now_ms();
	while (!req.done) {
		net_pump(5);
		if (now_ms() - start >= timeout_ms)
			return -2;
	}
	if (!req.ok)
		return -1;
	if (out != NULL)
		*out = req.addr;
	return 0;
}

int net_resolve(const char *host, uint32_t timeout_ms, char *ip_out,
    size_t ip_out_len)
{
	ip_addr_t addr;
	int rc = resolve_addr(host, &addr, timeout_ms);

	if (rc != 0)
		return rc;
	if (ip_out != NULL && ip_out_len > 0)
		ipaddr_ntoa_r(&addr, ip_out, (int)ip_out_len);
	return 0;
}

/* ---- HTTP/1.0 GET over lwIP raw TCP ---- */

struct http_request {
	struct tcp_pcb *pcb;
	char host[64];
	uint16_t port;
	char path[128];
	char *out;
	size_t out_cap;
	size_t out_len;
	bool overflow;
	bool done;
	bool ok;
	char *err;
	size_t err_cap;
};

static void http_set_err(struct http_request *r, const char *msg)
{
	if (r->err != NULL && r->err_cap > 0) {
		strncpy(r->err, msg, r->err_cap - 1);
		r->err[r->err_cap - 1] = '\0';
	}
}

static err_t http_connected_cb(void *arg, struct tcp_pcb *tpcb, err_t err)
{
	struct http_request *r = arg;
	char req[320];
	int n;

	if (err != ERR_OK) {
		http_set_err(r, "tcp connect failed");
		r->pcb = NULL;
		r->done = true;
		return ERR_OK;
	}
	r->pcb = tpcb;
	n = snprintf(req, sizeof(req),
	    "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: pico2bsd/0.1\r\n"
	    "Connection: close\r\n\r\n",
	    r->path, r->host);
	if (n <= 0 || (size_t)n >= sizeof(req)) {
		http_set_err(r, "request too long");
		tcp_abort(tpcb);
		r->pcb = NULL;
		r->done = true;
		return ERR_ABRT;
	}
	if (tcp_write(tpcb, req, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) {
		http_set_err(r, "tcp write failed");
		tcp_abort(tpcb);
		r->pcb = NULL;
		r->done = true;
		return ERR_ABRT;
	}
	tcp_output(tpcb);
	return ERR_OK;
}

static err_t http_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p,
    err_t err)
{
	struct http_request *r = arg;

	if (p == NULL) {
		r->done = true;
		r->pcb = NULL;
		tcp_close(tpcb);
		return ERR_OK;
	}
	if (err != ERR_OK) {
		http_set_err(r, "tcp receive error");
		r->done = true;
		pbuf_free(p);
		return ERR_OK;
	}
	if (r->out != NULL && r->out_cap > 0) {
		size_t room = (r->out_cap - 1) - r->out_len;
		size_t take = p->tot_len < room ? p->tot_len : room;
		if (take > 0) {
			pbuf_copy_partial(p, r->out + r->out_len, (u16_t)take, 0);
			r->out_len += take;
		}
		if (take < p->tot_len)
			r->overflow = true;
	}
	tcp_recved(tpcb, p->tot_len);
	pbuf_free(p);
	r->ok = true;
	return ERR_OK;
}

static void http_err_cb(void *arg, err_t err)
{
	struct http_request *r = arg;

	r->pcb = NULL;
	http_set_err(r, "tcp error");
	r->done = true;
}

int net_http_get(const char *url, char *out, size_t out_cap,
    size_t *out_len, char *err, size_t err_cap)
{
	struct http_request r;
	const char *p, *host_start, *path_start;
	size_t host_len;
	ip_addr_t addr;

	if (err != NULL && err_cap > 0)
		err[0] = '\0';
	if (out_len != NULL)
		*out_len = 0;
	if (url == NULL)
		return -1;
	memset(&r, 0, sizeof(r));
	r.out = out;
	r.out_cap = out_cap;
	r.err = err;
	r.err_cap = err_cap;
	if (out != NULL && out_cap > 0)
		out[0] = '\0';

	p = url;
	if (strncmp(p, "http://", 7) == 0)
		p += 7;
	host_start = p;
	path_start = strchr(p, '/');
	if (path_start == NULL)
		path_start = "/";
	else
		p = host_start;

	const char *host_end = path_start;
	/* host_end is either the slash or the end of the string. */
	if (*path_start == '/')
		host_end = path_start;
	else
		host_end = url + strlen(url);
	host_len = (size_t)(host_end - host_start);
	if (host_len == 0 || host_len >= sizeof(r.host)) {
		http_set_err(&r, "bad URL");
		return -1;
	}
	memcpy(r.host, host_start, host_len);
	r.host[host_len] = '\0';
	r.port = 80;

	char *colon = strchr(r.host, ':');
	if (colon != NULL) {
		*colon++ = '\0';
		unsigned long port = 0;
		while (*colon >= '0' && *colon <= '9') {
			port = port * 10 + (unsigned long)(*colon - '0');
			colon++;
		}
		if (port == 0 || port > 65535) {
			http_set_err(&r, "bad port");
			return -1;
		}
		r.port = (uint16_t)port;
	}
	if (strlen(path_start) >= sizeof(r.path)) {
		http_set_err(&r, "path too long");
		return -1;
	}
	strcpy(r.path, path_start);

	if (resolve_addr(r.host, &addr, 5000) != 0) {
		http_set_err(&r, "DNS failure");
		return -1;
	}

	cyw43_arch_lwip_begin();
	r.pcb = tcp_new();
	if (r.pcb == NULL) {
		cyw43_arch_lwip_end();
		http_set_err(&r, "no TCP PCB");
		return -1;
	}
	tcp_arg(r.pcb, &r);
	tcp_recv(r.pcb, http_recv_cb);
	tcp_err(r.pcb, http_err_cb);
	err_t er = tcp_connect(r.pcb, &addr, r.port, http_connected_cb);
	cyw43_arch_lwip_end();
	if (er != ERR_OK) {
		http_set_err(&r, "tcp connect failed");
		if (r.pcb != NULL) {
			cyw43_arch_lwip_begin();
			tcp_abort(r.pcb);
			cyw43_arch_lwip_end();
			r.pcb = NULL;
		}
		return -1;
	}

	uint32_t start = now_ms();
	while (!r.done) {
		net_pump(5);
		if (now_ms() - start >= 10000) {
			http_set_err(&r, "timeout");
			if (r.pcb != NULL) {
				cyw43_arch_lwip_begin();
				tcp_abort(r.pcb);
				cyw43_arch_lwip_end();
				r.pcb = NULL;
			}
			break;
		}
	}
	if (out != NULL && out_cap > 0)
		out[r.out_len] = '\0';
	if (out_len != NULL)
		*out_len = r.out_len;
	return r.ok ? 0 : -1;
}

/* ---- ICMP echo ---- */

struct ping_request {
	struct raw_pcb *pcb;
	uint16_t id;
	uint16_t seq;
	bool reply;
	ip_addr_t from;
};

static struct ping_request *ping_active;

static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p,
    const ip_addr_t *addr)
{
	struct icmp_echo_hdr *iecho;
	struct ping_request *r = arg;

	if (p->tot_len >= (IP_HLEN + sizeof(struct icmp_echo_hdr)) &&
	    pbuf_remove_header(p, IP_HLEN) == 0) {
		iecho = (struct icmp_echo_hdr *)p->payload;
		if (iecho->type == ICMP_ER &&
		    lwip_ntohs(iecho->id) == r->id &&
		    lwip_ntohs(iecho->seqno) == r->seq) {
			r->reply = true;
			if (addr != NULL)
				r->from = *addr;
			pbuf_free(p);
			return 1;
		}
		pbuf_add_header(p, IP_HLEN);
	}
	return 0;
}

static int ping_send_one(struct ping_request *r, const ip_addr_t *addr)
{
	const uint16_t payload = 32;
	const uint16_t len = sizeof(struct icmp_echo_hdr) + payload;
	struct pbuf *p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
	struct icmp_echo_hdr *iecho;

	if (p == NULL)
		return -1;
	iecho = (struct icmp_echo_hdr *)p->payload;
	iecho->type = ICMP_ECHO;
	iecho->code = 0;
	iecho->chksum = 0;
	iecho->id = lwip_htons(r->id);
	iecho->seqno = lwip_htons(r->seq);
	memset((uint8_t *)p->payload + sizeof(*iecho), 0x5a, payload);
	iecho->chksum = inet_chksum(p->payload, len);
	raw_sendto(r->pcb, p, addr);
	pbuf_free(p);
	return 0;
}

int net_ping(const char *host, int count, char *out, size_t out_cap)
{
	ip_addr_t addr;
	char ip_str[16];
	struct ping_request r;
	int sent = 0, received = 0;
	size_t used = 0;

	if (out != NULL && out_cap > 0)
		out[0] = '\0';
	if (count <= 0)
		count = 4;
	if (net_resolve(host, 5000, ip_str, sizeof(ip_str)) != 0) {
		if (out != NULL)
			snprintf(out, out_cap, "ping: cannot resolve %s\n",
			    host ? host : "");
		return 1;
	}
	if (!ipaddr_aton(ip_str, &addr)) {
		if (out != NULL)
			snprintf(out, out_cap, "ping: bad address %s\n", ip_str);
		return 1;
	}
	if (out != NULL)
		used += snprintf(out + used, used < out_cap ? out_cap - used : 0,
		    "PING %s (%s): 32 data bytes\n", host, ip_str);

	memset(&r, 0, sizeof(r));
	r.id = (uint16_t)(0x5042 ^ now_ms());
	cyw43_arch_lwip_begin();
	r.pcb = raw_new(IP_PROTO_ICMP);
	if (r.pcb != NULL) {
		raw_recv(r.pcb, ping_recv_cb, &r);
		raw_bind(r.pcb, IP_ADDR_ANY);
	}
	cyw43_arch_lwip_end();
	if (r.pcb == NULL) {
		if (out != NULL)
			snprintf(out + used, used < out_cap ? out_cap - used : 0,
			    "ping: no raw PCB\n");
		return 1;
	}
	ping_active = &r;

	for (int i = 0; i < count; i++) {
		r.seq = (uint16_t)(i + 1);
		r.reply = false;
		uint32_t t0 = now_ms();
		ping_send_one(&r, &addr);
		sent++;
		while (!r.reply && now_ms() - t0 < 1000)
			net_pump(5);
		if (out != NULL) {
			if (r.reply) {
				char from[16];
				ipaddr_ntoa_r(&r.from, from, sizeof(from));
				used += snprintf(out + used,
				    used < out_cap ? out_cap - used : 0,
				    "32 bytes from %s: icmp_seq=%u ttl=64 time=%lu ms\n",
				    from, (unsigned)r.seq,
				    (unsigned long)(now_ms() - t0));
			} else {
				used += snprintf(out + used,
				    used < out_cap ? out_cap - used : 0,
				    "Request timeout for icmp_seq %u\n",
				    (unsigned)r.seq);
			}
		}
		if (r.reply)
			received++;
	}
	ping_active = NULL;
	cyw43_arch_lwip_begin();
	raw_remove(r.pcb);
	cyw43_arch_lwip_end();
	if (out != NULL)
		snprintf(out + used, used < out_cap ? out_cap - used : 0,
		    "%d packets transmitted, %d received, %d%% packet loss\n",
		    sent, received, sent ? ((sent - received) * 100) / sent : 0);
	return received > 0 ? 0 : 1;
}
