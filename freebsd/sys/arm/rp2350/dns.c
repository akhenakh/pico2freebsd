/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Small DNS A-record resolver for the FreeBSD/RP2350 kernel shell.  Queries
 * the DHCP-configured resolver over a real FreeBSD UDP socket through the
 * imported mbuf/socket/netinet stack and et0.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>

#include <netinet/in.h>

extern uint32_t rp_eth_get_dns(void);
extern void rp_eth_poll(void);
extern int rp_eth_arp_resolve(uint32_t ip_host);

#define	DNS_PORT		53
#define	DNS_HEADER_LEN		12
#define	DNS_MAX_NAME		255

static uint16_t rp_dns_next_id;

static int
rp_dns_encode_name(const char *name, uint8_t *out, size_t cap)
{
	const char *p = name;
	size_t pos = 0;
	size_t total = 0;

	if (name == NULL || name[0] == '\0')
		return (-1);
	if (strlen(name) >= DNS_MAX_NAME)
		return (-1);
	while (*p != '\0') {
		const char *dot = strchr(p, '.');
		size_t len = dot != NULL ? (size_t)(dot - p) : strlen(p);

		if (len == 0 || len > 63)
			return (-1);
		total += len + 1;
		if (total >= DNS_MAX_NAME || pos + len + 2 > cap)
			return (-1);
		out[pos++] = (uint8_t)len;
		memcpy(out + pos, p, len);
		pos += len;
		if (dot == NULL) {
			p += len;
			break;
		}
		p = dot + 1;
		if (*p == '\0')
			break;
	}
	if (pos + 1 > cap)
		return (-1);
	out[pos++] = 0;
	return ((int)pos);
}

static int
rp_dns_skip_name(const uint8_t *msg, size_t len, size_t *off)
{
	size_t p = *off;

	while (p < len) {
		uint8_t b = msg[p];

		if (b == 0) {
			*off = p + 1;
			return (0);
		}
		if ((b & 0xc0) == 0xc0) {
			if (p + 1 >= len)
				return (-1);
			*off = p + 2;
			return (0);
		}
		if ((b & 0xc0) != 0)
			return (-1);
		if (p + 1 + b > len)
			return (-1);
		p += 1 + b;
	}
	return (-1);
}

int
rp_dns_resolve(const char *name, char *out, size_t cap)
{
	struct sockaddr_in dst;
	struct socket *so = NULL;
	struct uio uio;
	struct iovec iov;
	static uint8_t query[512], reply[512];
	uint32_t server;
	uint16_t id, flags, qdcount, ancount;
	size_t qlen, off, got;
	size_t used = 0;
	int error, i, found = 0, n;
	uint8_t *p;

	if (cap == 0)
		return (0);
	if (name == NULL || name[0] == '\0')
		return (snprintf(out, cap, "dns: missing name\n"));
	server = rp_eth_get_dns();
	if (server == 0)
		return (snprintf(out, cap, "dns: no resolver configured\n"));
	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;
	if (rp_eth_arp_resolve(server) != 0)
		return (snprintf(out, cap, "dns: ARP timeout for resolver\n"));

	bzero(query, sizeof(query));
	id = ++rp_dns_next_id;
	if (id == 0)
		id = ++rp_dns_next_id;
	query[0] = (uint8_t)(id >> 8);
	query[1] = (uint8_t)id;
	query[2] = 0x01;	/* RD */
	query[5] = 1;		/* QDCOUNT */
	p = query + DNS_HEADER_LEN;
	n = rp_dns_encode_name(name, p, sizeof(query) - DNS_HEADER_LEN - 4);
	if (n < 0)
		return (snprintf(out, cap, "dns: invalid name %.80s\n", name));
	qlen = (size_t)(DNS_HEADER_LEN + n);
	query[qlen++] = 0;
	query[qlen++] = 1;	/* QTYPE A */
	query[qlen++] = 0;
	query[qlen++] = 1;	/* QCLASS IN */

	error = socreate(PF_INET, &so, SOCK_DGRAM, IPPROTO_UDP,
	    curthread->td_ucred, curthread);
	if (error != 0)
		return (snprintf(out, cap, "dns: socreate failed %d\n", error));
	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_port = htons(DNS_PORT);
	dst.sin_addr.s_addr = htonl(server);
	bzero(&uio, sizeof(uio));
	iov.iov_base = query;
	iov.iov_len = qlen;
	uio.uio_iov = &iov;
	uio.uio_iovcnt = 1;
	uio.uio_resid = (ssize_t)qlen;
	uio.uio_rw = UIO_WRITE;
	uio.uio_segflg = UIO_SYSSPACE;
	uio.uio_td = curthread;
	error = sosend(so, (struct sockaddr *)&dst, &uio, NULL, NULL,
	    MSG_DONTWAIT, curthread);
	if (error != 0) {
		soclose(so);
		return (snprintf(out, cap, "dns: send failed %d\n", error));
	}
	got = 0;
	for (i = 0; i < 5000; i++) {
		int sflags = MSG_DONTWAIT;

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
		error = soreceive(so, NULL, &uio, NULL, NULL, &sflags);
		if (error == 0) {
			got = sizeof(reply) - (size_t)uio.uio_resid;
			if (got >= DNS_HEADER_LEN &&
			    reply[0] == query[0] && reply[1] == query[1])
				break;
			got = 0;
		}
		DELAY(100);
	}
	soclose(so);
	if (got < DNS_HEADER_LEN)
		return (snprintf(out, cap, "dns: timeout resolving %.80s\n", name));
	flags = (uint16_t)((reply[2] << 8) | reply[3]);
	if ((flags & 0x8000) == 0)
		return (snprintf(out, cap, "dns: bad reply for %.80s\n", name));
	n = flags & 0x0f;
	if (n != 0) {
		const char *rcode = n == 2 ? "SERVFAIL" :
		    n == 3 ? "NXDOMAIN" : "error";
		return (snprintf(out, cap, "dns: %.80s: %s (rcode=%d)\n",
		    name, rcode, n));
	}
	qdcount = (uint16_t)((reply[4] << 8) | reply[5]);
	ancount = (uint16_t)((reply[6] << 8) | reply[7]);
	off = DNS_HEADER_LEN;
	for (i = 0; i < qdcount; i++) {
		if (rp_dns_skip_name(reply, got, &off) != 0 || off + 4 > got)
			return (snprintf(out, cap, "dns: malformed question\n"));
		off += 4;
	}
	for (i = 0; i < ancount; i++) {
		uint16_t type, rclass, rdlen;

		if (rp_dns_skip_name(reply, got, &off) != 0 ||
		    off + 10 > got)
			break;
		type = (uint16_t)((reply[off] << 8) | reply[off + 1]);
		rclass = (uint16_t)((reply[off + 2] << 8) | reply[off + 3]);
		rdlen = (uint16_t)((reply[off + 8] << 8) | reply[off + 9]);
		off += 10;
		if (off + rdlen > got)
			break;
		if (type == 1 && rclass == 1 && rdlen == 4) {
			int written;

			if (used >= cap)
				break;
			written = snprintf(out + used, cap - used,
			    "dns: %s -> %u.%u.%u.%u\n", name,
			    reply[off], reply[off + 1], reply[off + 2],
			    reply[off + 3]);
			if (written <= 0)
				break;
			if ((size_t)written >= cap - used) {
				used = cap - 1;
				found++;
				break;
			}
			used += (size_t)written;
			found++;
		}
		off += rdlen;
	}
	if (found == 0)
		return (snprintf(out, cap, "dns: %.80s: no A records\n", name));
	return ((int)used);
}
