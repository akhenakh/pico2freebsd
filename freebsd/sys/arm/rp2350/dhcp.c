/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * DHCPv4 client for the FreeBSD/RP2350 et0 bridge.
 *
 * Uses the real FreeBSD UDP/IPv4 stack through a kernel socket bound to
 * 0.0.0.0:68 and rewrites the et0 ifaddr, broadcast address and gateway
 * nexthop from the lease.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/sockopt.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>

#include <netinet/in.h>

#define DHCP_PORT_SERVER	67
#define DHCP_PORT_CLIENT	68
#define DHCP_MAGIC		0x63825363u

extern int rp_eth_link_up(void);
extern void rp_eth_get_mac(uint8_t mac[6]);
extern void rp_eth_poll(void);
extern void rp_eth_configure(uint32_t ip, uint32_t mask, uint32_t gateway,
    uint32_t dns, uint32_t lease);

struct dhcp_lease {
	uint32_t ip;
	uint32_t mask;
	uint32_t gateway;
	uint32_t dns;
	uint32_t server;
	uint32_t lease;
	uint8_t msgtype;
};

static uint16_t
dhcp_get16(const uint8_t *p)
{
	return ((uint16_t)((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t
dhcp_get32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
}

static void
dhcp_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void
dhcp_put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static int
dhcp_ip_atoi(uint32_t *out, const uint8_t *p)
{
	*out = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
	return (0);
}

static void
dhcp_fmt_ip(uint32_t ip, char *buf, size_t len)
{
	snprintf(buf, len, "%u.%u.%u.%u", (ip >> 24) & 0xff,
	    (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
}

static size_t
dhcp_make_packet(uint8_t *pkt, size_t cap, uint8_t msgtype, uint32_t xid,
    const uint8_t mac[6], uint32_t requested, uint32_t server)
{
	size_t off;

	if (cap < 300)
		return (0);
	bzero(pkt, 300);
	pkt[0] = 1;	/* BOOTREQUEST */
	pkt[1] = 1;	/* Ethernet */
	pkt[2] = 6;	/* hlen */
	dhcp_put32(pkt + 4, xid);
	dhcp_put16(pkt + 10, 0x8000);	/* broadcast replies */
	memcpy(pkt + 28, mac, 6);
	dhcp_put32(pkt + 236, DHCP_MAGIC);
	off = 240;
	pkt[off++] = 53;
	pkt[off++] = 1;
	pkt[off++] = msgtype;
	if (msgtype == 3) {
		pkt[off++] = 50;
		pkt[off++] = 4;
		dhcp_put32(pkt + off, requested);
		off += 4;
		if (server != 0) {
			pkt[off++] = 54;
			pkt[off++] = 4;
			dhcp_put32(pkt + off, server);
			off += 4;
		}
	}
	if (msgtype == 1 || msgtype == 3) {
		pkt[off++] = 55;	/* parameter request list */
		pkt[off++] = 6;
		pkt[off++] = 1;	/* subnet mask */
		pkt[off++] = 3;	/* router */
		pkt[off++] = 6;	/* DNS */
		pkt[off++] = 15;	/* domain */
		pkt[off++] = 51;	/* lease */
		pkt[off++] = 54;	/* server id */
	}
	pkt[off++] = 255;
	return (off);
}

static int
dhcp_parse_packet(const uint8_t *pkt, size_t len, uint32_t xid,
    const uint8_t mac[6], struct dhcp_lease *lease)
{
	size_t off;
	int got_type = 0;

	if (len < 240 || pkt[0] != 2 || pkt[1] != 1 || pkt[2] != 6)
		return (EINVAL);
	if (dhcp_get32(pkt + 4) != xid)
		return (EINVAL);
	if (memcmp(pkt + 28, mac, 6) != 0)
		return (EINVAL);
	if (dhcp_get32(pkt + 236) != DHCP_MAGIC)
		return (EINVAL);
	bzero(lease, sizeof(*lease));
	lease->ip = dhcp_get32(pkt + 16);
	lease->mask = 0xffffff00u;
	lease->gateway = dhcp_get32(pkt + 20);
	off = 240;
	while (off < len) {
		uint8_t code = pkt[off++];
		uint8_t olen;
		const uint8_t *val;

		if (code == 0)
			continue;
		if (code == 255)
			break;
		if (off >= len)
			break;
		olen = pkt[off++];
		if (off + olen > len)
			break;
		val = pkt + off;
		off += olen;
		switch (code) {
		case 53:
			if (olen >= 1) {
				lease->msgtype = val[0];
				got_type = 1;
			}
			break;
		case 1:
			if (olen >= 4)
				lease->mask = dhcp_get32(val);
			break;
		case 3:
			if (olen >= 4)
				lease->gateway = dhcp_get32(val);
			break;
		case 6:
			if (olen >= 4)
				lease->dns = dhcp_get32(val);
			break;
		case 51:
			if (olen >= 4)
				lease->lease = dhcp_get32(val);
			break;
		case 54:
			if (olen >= 4)
				lease->server = dhcp_get32(val);
			break;
		default:
			break;
		}
	}
	return (got_type ? 0 : EINVAL);
}

static int
dhcp_send_packet(struct socket *so, const uint8_t *pkt, size_t len)
{
	struct sockaddr_in dst;
	struct uio uio;
	struct iovec iov;

	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_port = htons(DHCP_PORT_SERVER);
	dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	bzero(&uio, sizeof(uio));
	iov.iov_base = (void *)(uintptr_t)pkt;
	iov.iov_len = len;
	uio.uio_iov = &iov;
	uio.uio_iovcnt = 1;
	uio.uio_resid = (ssize_t)len;
	uio.uio_rw = UIO_WRITE;
	uio.uio_segflg = UIO_SYSSPACE;
	uio.uio_td = curthread;
	return (sosend(so, (struct sockaddr *)&dst, &uio, NULL, NULL,
	    MSG_DONTWAIT, curthread));
}

static int
dhcp_recv_packet(struct socket *so, uint32_t xid, const uint8_t mac[6],
    struct dhcp_lease *lease, int max_iters)
{
	uint8_t reply[600];
	int i, error;

	for (i = 0; i < max_iters; i++) {
		struct uio uio;
		struct iovec iov;
		int flags = MSG_DONTWAIT;

		rp_eth_poll();
		bzero(reply, sizeof(reply));
		bzero(&uio, sizeof(uio));
		iov.iov_base = reply;
		iov.iov_len = sizeof(reply);
		uio.uio_iov = &iov;
		uio.uio_iovcnt = 1;
		uio.uio_resid = (ssize_t)sizeof(reply);
		uio.uio_rw = UIO_READ;
		uio.uio_segflg = UIO_SYSSPACE;
		uio.uio_td = curthread;
		error = soreceive(so, NULL, &uio, NULL, NULL, &flags);
		if (error == 0) {
			size_t got = sizeof(reply) - (size_t)uio.uio_resid;
			if (dhcp_parse_packet(reply, got, xid, mac, lease) == 0)
				return (0);
		}
		DELAY(100);
	}
	return (ETIMEDOUT);
}

int
rp_dhcp_run(void)
{
	struct sockaddr_in bind_sin;
	struct socket *so = NULL;
	struct dhcp_lease offer, ack;
	uint8_t pkt[300], mac[6];
	uint32_t xid;
	size_t len;
	int error, one = 1, i;

	rp_eth_get_mac(mac);
	xid = arc4random();
	if (xid == 0)
		xid = 0x12345678u;

	error = socreate(PF_INET, &so, SOCK_DGRAM, IPPROTO_UDP,
	    curthread->td_ucred, curthread);
	if (error != 0)
		return (error);
	(void)so_setsockopt(so, SOL_SOCKET, SO_BROADCAST, &one,
	    sizeof(one));
	bzero(&bind_sin, sizeof(bind_sin));
	bind_sin.sin_len = sizeof(bind_sin);
	bind_sin.sin_family = AF_INET;
	bind_sin.sin_port = htons(DHCP_PORT_CLIENT);
	bind_sin.sin_addr.s_addr = htonl(INADDR_ANY);
	error = sobind(so, (struct sockaddr *)&bind_sin, curthread);
	if (error != 0)
		goto out;

	for (i = 0; i < 3; i++) {
		len = dhcp_make_packet(pkt, sizeof(pkt), 1, xid, mac, 0, 0);
		error = dhcp_send_packet(so, pkt, len);
		if (error != 0)
			goto out;
		error = dhcp_recv_packet(so, xid, mac, &offer, 5000);
		if (error == 0 && offer.msgtype == 2)
			break;
		error = ETIMEDOUT;
	}
	if (error != 0)
		goto out;

	/* Guard against loops if a server sends a NULL/odd address. */
	if (offer.ip == 0) {
		error = EINVAL;
		goto out;
	}
	len = dhcp_make_packet(pkt, sizeof(pkt), 3, xid, mac, offer.ip,
	    offer.server);
	error = dhcp_send_packet(so, pkt, len);
	if (error != 0)
		goto out;
	for (i = 0; i < 3; i++) {
		error = dhcp_recv_packet(so, xid, mac, &ack, 5000);
		if (error == 0 && ack.msgtype == 5)
			break;
		error = ETIMEDOUT;
	}
	if (error != 0)
		goto out;

	if (ack.ip == 0)
		ack.ip = offer.ip;
	if (ack.mask == 0)
		ack.mask = offer.mask;
	if (ack.gateway == 0)
		ack.gateway = offer.gateway;
	if (ack.dns == 0)
		ack.dns = offer.dns;
	if (ack.lease == 0)
		ack.lease = offer.lease;
	rp_eth_configure(ack.ip, ack.mask, ack.gateway, ack.dns,
	    ack.lease);
	{
		char ipb[20], maskb[20], gwb[20], dnsb[20];

		dhcp_fmt_ip(ack.ip, ipb, sizeof(ipb));
		dhcp_fmt_ip(ack.mask, maskb, sizeof(maskb));
		dhcp_fmt_ip(ack.gateway, gwb, sizeof(gwb));
		dhcp_fmt_ip(ack.dns, dnsb, sizeof(dnsb));
		printf("rp2350: DHCP lease %s mask %s gw %s dns %s "
		    "lease %us\n", ipb, maskb, gwb, dnsb,
		    (unsigned)ack.lease);
	}
	error = 0;
out:
	if (so != NULL)
		soclose(so);
	if (error != 0)
		printf("rp2350: DHCP failed: %d\n", error);
	return (error);
}
