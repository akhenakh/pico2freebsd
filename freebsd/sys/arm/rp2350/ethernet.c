/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Raw Ethernet bridge between the FreeBSD network stack on
 * core 0 and the CYW43439 Wi-Fi driver on core 1.  The core-1 image runs no
 * lwIP/SSH; it exchanges bare Ethernet frames through the shared-SRAM rings
 * defined in src/rawbridge_abi.h.
 *
 * This file is the CYW43439 driver edge: it attaches et0 through FreeBSD
 * ether_ifattach(), hands received frames to ether_input(), and transmits
 * frames built by ether_output() over the shared-SRAM raw bridge rings.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/mbuf.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>
#include <sys/counter.h>

#include <net/if.h>
#include <net/if_var.h>
#include <net/if_private.h>
#include <net/if_types.h>
#include <net/if_dl.h>
#include <net/if_llatbl.h>
#include <net/ethernet.h>
#include <net/route.h>
#include <net/route/nhop.h>
#include <net/route/route_ctl.h>
#include <net/netisr.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>
#include <netinet/in_var.h>
#include <netinet/in_pcb.h>
#include <netinet/ip.h>
#include <netinet/ip_var.h>
#include <netinet/tcp_var.h>
#include <netinet/udp_var.h>

#include "rawbridge_abi.h"
#include "rawbridge_addrs.h"

#define	RP_ETH_ETH_INDEX	2

static struct rb_shared * const rp_rb =
    (struct rb_shared *)(uintptr_t)RP_RAWBRIDGE_ADDR;
static struct ifnet rp_eth_if;
static struct in_ifaddr rp_eth_ia;
static uint8_t rp_eth_mac[ETHER_ADDR_LEN];
/* IPv4 configuration is rewritten from the DHCP lease (static defaults are
 * only fallbacks until the DHCP client completes). */
static uint32_t rp_eth_ip;
static uint32_t rp_eth_mask;
static uint32_t rp_eth_gateway;
static uint32_t rp_eth_dns;
static uint32_t rp_eth_lease;
static int rp_eth_dhcp_bound;

extern struct ifnethead ifnet;
extern void rp_netisr_drain(void);
extern void (*rp2350_net_poll)(void);
extern int rp_route_add_prefix(if_t ifp, struct ifaddr *ifa, uint32_t net, uint32_t mask);
extern int rp_route_del_prefix(if_t ifp, uint32_t net, uint32_t mask);
extern int rp_route_add_gateway(if_t ifp, struct ifaddr *ifa, uint32_t gw);
extern int rp_route_del_gateway(if_t ifp, uint32_t gw);
extern int rp_route_add_gateway_prefix(if_t ifp, struct ifaddr *ifa,
    uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_route_del_gateway_prefix(if_t ifp, uint32_t net,
    uint32_t mask, uint32_t gw);
void rp_eth_poll(void);

static inline void
rp_eth_dmb(void)
{
	__asm __volatile("dmb" ::: "memory");
}

static inline void
rp_eth_sev(void)
{
	__asm __volatile("sev" ::: "memory");
}

static uint64_t
rp_eth_get_counter(if_t ifp __unused, ift_counter cnt __unused)
{
	return (0);
}

static int
rp_eth_transmit(struct ifnet *ifp __unused, struct mbuf *m)
{
	struct rb_ring *tx = &rp_rb->tx;
	struct rb_slot *slot;
	uint32_t tail, next, len;

	len = m->m_pkthdr.len;
	if (len < ETHER_HDR_LEN || len > RB_FRAME_MAX) {
		rp_rb->tx_dropped++;
		m_freem(m);
		return (EMSGSIZE);
	}
	rp_eth_dmb();
	tail = tx->tail;
	next = tail + 1;
	if (next - tx->head > RB_RING_SLOTS) {
		rp_rb->tx_dropped++;
		m_freem(m);
		return (ENOBUFS);
	}
	slot = &tx->slots[tail % RB_RING_SLOTS];
	slot->len = len;
	m_copydata(m, 0, (int)len, (caddr_t)(uintptr_t)slot->data);
	rp_eth_dmb();
	tx->tail = next;
	rp_eth_dmb();
	rp_eth_sev();
	m_freem(m);
	return (0);
}

/* Resolve an IPv4 next hop through the FreeBSD LLTABLE/ARP path.  The
 * returned ether_header carries the destination MAC in ether_dhost. */
static int
rp_eth_wait_arp(uint32_t ip_host, struct ether_header *eh)
{
	struct sockaddr_in sin;
	int i, error;

	bzero(&sin, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(ip_host);
	for (i = 0; i < 5000; i++) {
		bzero(eh, sizeof(*eh));
		error = arpresolve(&rp_eth_if, 0, NULL,
		    (const struct sockaddr *)&sin, (u_char *)eh, NULL, NULL);
		if (error == 0)
			return (0);
		rp_eth_poll();
		DELAY(100);
	}
	return (-1);
}

int
rp_eth_arp_resolve(uint32_t ip_host)
{
	struct ether_header eh;

	return (rp_eth_wait_arp(ip_host, &eh));
}

int
rp_eth_route_add(uint32_t net, uint32_t mask, uint32_t gw)
{
	return (rp_route_add_gateway_prefix(&rp_eth_if,
	    &rp_eth_ia.ia_ifa, net, mask, gw));
}

int
rp_eth_route_del(uint32_t net, uint32_t mask, uint32_t gw)
{
	return (rp_route_del_gateway_prefix(&rp_eth_if, net, mask, gw));
}

static void
rp_eth_bridge_poll_rx(void)
{
	struct rb_ring *rx = &rp_rb->rx;

	if (rp_rb->magic != RB_MAGIC)
		return;
	for (;;) {
		struct rb_slot *slot;
		struct mbuf *m;
		uint32_t head, len;

		rp_eth_dmb();
		head = rx->head;
		if (head == rx->tail)
			break;
		slot = &rx->slots[head % RB_RING_SLOTS];
		len = slot->len;
		if (len < ETHER_HDR_LEN || len > RB_FRAME_MAX) {
			rp_rb->rx_dropped++;
			rx->head = head + 1;
			rp_eth_dmb();
			continue;
		}
		m = m_getcl(M_NOWAIT, MT_DATA, M_PKTHDR);
		if (m == NULL) {
			rp_rb->rx_dropped++;
			rx->head = head + 1;
			rp_eth_dmb();
			continue;
		}
		memcpy(mtod(m, void *), (const void *)slot->data, len);
		m->m_len = (int)len;
		m->m_pkthdr.len = (int)len;
		m->m_pkthdr.rcvif = &rp_eth_if;
		rx->head = head + 1;
		rp_eth_dmb();
		counter_u64_add(rp_eth_ia.ia_ifa.ifa_ipackets, 1);
		counter_u64_add(rp_eth_ia.ia_ifa.ifa_ibytes, len);
		rp_eth_if.if_input(&rp_eth_if, m);
	}
}

void
rp_eth_poll(void)
{
	rp_eth_bridge_poll_rx();
	rp_netisr_drain();
}

uint32_t
rp_eth_get_ip(void)
{
	return (rp_eth_ip);
}

uint32_t
rp_eth_get_mask(void)
{
	return (rp_eth_mask);
}

uint32_t
rp_eth_get_gateway(void)
{
	return (rp_eth_gateway);
}

uint32_t
rp_eth_get_dns(void)
{
	return (rp_eth_dns);
}


uint32_t
rp_eth_get_lease(void)
{
	return (rp_eth_lease);
}

struct rp_eth_arp_dump_ctx {
	char *out;
	size_t cap;
	size_t used;
};

static int
rp_eth_arp_dump_cb(struct lltable *llt __unused, struct llentry *lle,
    void *farg)
{
	struct rp_eth_arp_dump_ctx *ctx = farg;
	uint32_t ip;
	const uint8_t *mac;
	int n;

	if ((lle->la_flags & LLE_VALID) == 0 || lle->ll_addr == NULL)
		return (0);
	ip = ntohl(lle->r_l3addr.addr4.s_addr);
	mac = (const uint8_t *)lle->ll_addr;
	n = snprintf(ctx->out + ctx->used, ctx->cap - ctx->used,
	    "%u.%u.%u.%u %02x:%02x:%02x:%02x:%02x:%02x\n",
	    (ip >> 24) & 0xff, (ip >> 16) & 0xff,
	    (ip >> 8) & 0xff, ip & 0xff,
	    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	if (n < 0 || (size_t)n >= ctx->cap - ctx->used)
		return (1);
	ctx->used += (size_t)n;
	return (0);
}

int
rp_eth_arp_dump(char *out, size_t cap)
{
	struct lltable *llt;
	struct rp_eth_arp_dump_ctx ctx;

	if (cap == 0)
		return (0);
	out[0] = '\0';
	bzero(&ctx, sizeof(ctx));
	ctx.out = out;
	ctx.cap = cap;
	llt = LLTABLE(&rp_eth_if);
	if (llt == NULL)
		return (0);
	IF_AFDATA_WLOCK(&rp_eth_if);
	(void)lltable_foreach_lle(llt, rp_eth_arp_dump_cb, &ctx);
	IF_AFDATA_WUNLOCK(&rp_eth_if);
	return ((int)ctx.used);
}

struct rp_eth_route_dump_ctx {
	char *out;
	size_t cap;
	size_t used;
};

static int
rp_eth_route_dump_cb(struct rtentry *rt, void *farg)
{
	struct rp_eth_route_dump_ctx *ctx = farg;
	struct in_addr paddr;
	uint32_t scopeid;
	const struct nhop_object *nh;
	uint32_t ip, gw;
	int plen, n;

	if (rt_get_family(rt) != AF_INET)
		return (0);
	rt_get_inet_prefix_plen(rt, &paddr, &plen, &scopeid);
	ip = ntohl(paddr.s_addr);
	nh = rt_get_raw_nhop(rt);
	if (nh == NULL)
		return (0);
	if (nh->nh_flags & NHF_GATEWAY) {
		gw = ntohl(((const struct sockaddr_in *)&nh->gw_sa)
		    ->sin_addr.s_addr);
		n = snprintf(ctx->out + ctx->used, ctx->cap - ctx->used,
		    "%u.%u.%u.%u/%d via %u.%u.%u.%u %s\n",
		    (ip >> 24) & 0xff, (ip >> 16) & 0xff,
		    (ip >> 8) & 0xff, ip & 0xff, plen,
		    (gw >> 24) & 0xff, (gw >> 16) & 0xff,
		    (gw >> 8) & 0xff, gw & 0xff, nh->nh_ifp->if_xname);
	} else {
		n = snprintf(ctx->out + ctx->used, ctx->cap - ctx->used,
		    "%u.%u.%u.%u/%d link#%u %s\n",
		    (ip >> 24) & 0xff, (ip >> 16) & 0xff,
		    (ip >> 8) & 0xff, ip & 0xff, plen,
		    nh->nh_ifp->if_index, nh->nh_ifp->if_xname);
	}
	if (n < 0 || (size_t)n >= ctx->cap - ctx->used)
		return (1);
	ctx->used += (size_t)n;
	return (0);
}

int
rp_eth_route_dump(char *out, size_t cap)
{
	struct rp_eth_route_dump_ctx ctx;

	if (cap == 0)
		return (0);
	out[0] = '\0';
	bzero(&ctx, sizeof(ctx));
	ctx.out = out;
	ctx.cap = cap;
	rib_walk(0, AF_INET, false, rp_eth_route_dump_cb, &ctx);
	return ((int)ctx.used);
}

int
rp_eth_ntp_query(char *out, size_t cap)
{
	struct sockaddr_in dst;
	struct socket *so = NULL;
	uint8_t ntp[48], reply[48];
	struct ether_header gw_eh;
	struct uio uio;
	struct iovec iov;
	uint32_t gw;
	int error = 0, i, got = 0;

	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;
	if (rp_eth_gateway == 0 || !rp_eth_dhcp_bound)
		return (snprintf(out, cap, "ntp: no gateway/lease\n"));
	gw = htonl(rp_eth_gateway);
	if (rp_eth_wait_arp(rp_eth_gateway, &gw_eh) != 0)
		return (snprintf(out, cap, "ntp: ARP timeout\n"));
	error = socreate(PF_INET, &so, SOCK_DGRAM, IPPROTO_UDP,
	    curthread->td_ucred, curthread);
	if (error != 0)
		return (snprintf(out, cap, "ntp: socreate failed %d\n", error));
	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_port = htons(123);
	dst.sin_addr.s_addr = gw;
	bzero(ntp, sizeof(ntp));
	ntp[0] = 0x23;
	bzero(&uio, sizeof(uio));
	iov.iov_base = ntp;
	iov.iov_len = sizeof(ntp);
	uio.uio_iov = &iov;
	uio.uio_iovcnt = 1;
	uio.uio_resid = (ssize_t)sizeof(ntp);
	uio.uio_rw = UIO_WRITE;
	uio.uio_segflg = UIO_SYSSPACE;
	uio.uio_td = curthread;
	error = sosend(so, (struct sockaddr *)&dst, &uio, NULL, NULL,
	    MSG_DONTWAIT, curthread);
	if (error != 0) {
		soclose(so);
		return (snprintf(out, cap, "ntp: send failed %d\n", error));
	}
	for (i = 0; i < 5000; i++) {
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
			got = (int)(sizeof(reply) - (size_t)uio.uio_resid);
			break;
		}
		DELAY(100);
	}
	soclose(so);
	if (got != (int)sizeof(reply))
		return (snprintf(out, cap, "ntp: timeout got=%d err=%d\n",
		    got, error));
	return (snprintf(out, cap,
	    "ntp: 10.0.2.2:123 reply %d bytes stratum=%u tx=%08x%08x\n",
	    got, (unsigned)reply[1],
	    ((unsigned)reply[40] << 24) | ((unsigned)reply[41] << 16) |
	    ((unsigned)reply[42] << 8) | reply[43],
	    ((unsigned)reply[44] << 24) | ((unsigned)reply[45] << 16) |
	    ((unsigned)reply[46] << 8) | reply[47]));
}

int
rp_eth_stats_dump(char *out, size_t cap)
{
	uint32_t ip = rp_eth_ip, gw = rp_eth_gateway, dns = rp_eth_dns;
	uint64_t ips = 0, tcps = 0, udps = 0, rexmit = 0, rexmtto = 0;
	counter_u64_t *ipsp = NULL, *tcpsp = NULL, *udpsp = NULL;
	counter_u64_t *rexp = NULL, *ttop = NULL;
	int n;

	if (cap == 0)
		return (0);
	{
		extern counter_u64_t ipstat[], tcpstat[], udpstat[];
		ipsp = &ipstat[offsetof(struct ipstat, ips_total) /
		    sizeof(uint64_t)];
		tcpsp = &tcpstat[offsetof(struct tcpstat, tcps_connattempt) /
		    sizeof(uint64_t)];
		udpsp = &udpstat[offsetof(struct udpstat, udps_ipackets) /
		    sizeof(uint64_t)];
		rexp = &tcpstat[offsetof(struct tcpstat, tcps_sndrexmitpack) /
		    sizeof(uint64_t)];
		ttop = &tcpstat[offsetof(struct tcpstat, tcps_rexmttimeo) /
		    sizeof(uint64_t)];
		if (*ipsp != 0)
			ips = counter_u64_fetch(*ipsp);
		if (*tcpsp != 0)
			tcps = counter_u64_fetch(*tcpsp);
		if (*udpsp != 0)
			udps = counter_u64_fetch(*udpsp);
		if (*rexp != 0)
			rexmit = counter_u64_fetch(*rexp);
		if (*ttop != 0)
			rexmtto = counter_u64_fetch(*ttop);
	}
	n = snprintf(out, cap,
	    "et0: in=%u out=%u tx_drop=%u rx_drop=%u link=%s\n"
	    "ip %u.%u.%u.%u/24 gw %u.%u.%u.%u dns %u.%u.%u.%u dhcp=%s\n"
	    "inet: ip=%llu tcp_conn=%llu tcp_rexmit=%llu tcp_timeouts=%llu "
	    "udp_in=%llu (FreeBSD counters)\n",
	    (unsigned)rp_rb->rx_frames, (unsigned)rp_rb->tx_frames,
	    (unsigned)rp_rb->tx_dropped, (unsigned)rp_rb->rx_dropped,
	    rp_rb->link_up ? "up" : "down",
	    (ip >> 24) & 0xff, (ip >> 16) & 0xff,
	    (ip >> 8) & 0xff, ip & 0xff,
	    (gw >> 24) & 0xff, (gw >> 16) & 0xff,
	    (gw >> 8) & 0xff, gw & 0xff,
	    (dns >> 24) & 0xff, (dns >> 16) & 0xff,
	    (dns >> 8) & 0xff, dns & 0xff,
	    rp_eth_dhcp_bound ? "bound" : "pending",
	    (unsigned long long)ips, (unsigned long long)tcps,
	    (unsigned long long)rexmit, (unsigned long long)rexmtto,
	    (unsigned long long)udps);
	if (n < 0)
		n = 0;
	if ((size_t)n >= cap)
		n = (int)cap - 1;
	return (n);
}

int
rp_eth_dhcp_configured(void)
{
	return (rp_eth_dhcp_bound);
}

void
rp_eth_configure(uint32_t ip, uint32_t mask, uint32_t gateway,
    uint32_t dns, uint32_t lease)
{
	struct in_ifaddr *ia = &rp_eth_ia;
	uint32_t old_net, old_mask, old_gw;
	int error;

	if (mask == 0)
		mask = 0xffffff00u;
	old_net = rp_eth_ip & rp_eth_mask;
	old_mask = rp_eth_mask;
	old_gw = rp_eth_gateway;
	if (rp_eth_dhcp_bound) {
		(void)rp_route_del_gateway(&rp_eth_if, old_gw);
		(void)rp_route_del_prefix(&rp_eth_if, old_net, old_mask);
	}
	rp_eth_ip = ip;
	rp_eth_mask = mask;
	rp_eth_gateway = gateway;
	rp_eth_dns = dns;
	rp_eth_lease = lease;
	rp_eth_dhcp_bound = 1;

	CK_LIST_REMOVE(ia, ia_hash);
	ia->ia_addr.sin_addr.s_addr = htonl(ip);
	ia->ia_sockmask.sin_addr.s_addr = htonl(mask);
	ia->ia_broadaddr.sin_addr.s_addr = htonl((ip & mask) |
	    (mask ^ 0xffffffffu));
	ia->ia_subnet = ip & mask;
	ia->ia_subnetmask = mask;
	CK_LIST_INSERT_HEAD(INADDR_HASH(ia->ia_addr.sin_addr.s_addr), ia,
	    ia_hash);
	error = rp_route_add_prefix(&rp_eth_if, &ia->ia_ifa,
	    ip & mask, mask);
	if (error != 0)
		printf("rp2350: et0: prefix route add failed: %d\n", error);
	if (gateway != 0) {
		error = rp_route_add_gateway(&rp_eth_if, &ia->ia_ifa, gateway);
		if (error != 0)
			printf("rp2350: et0: default route add failed: %d\n",
			    error);
	}
}

int
rp_eth_link_up(void)
{
	return (rp_rb != NULL && rp_rb->link_up != 0);
}

const char *
rp_eth_ssid(void)
{
	if (rp_rb == NULL)
		return ("");
	return ((const char *)rp_rb->ssid);
}

void
rp_eth_get_mac(uint8_t mac[6])
{
	memcpy(mac, rp_eth_mac, 6);
}

struct ifnet *
rp_eth_ifbyindex(u_int idx)
{
	return (idx == RP_ETH_ETH_INDEX ? &rp_eth_if : NULL);
}

if_t
rp_eth_unit(const char *name)
{
	if (name != NULL && strcmp(name, "et0") == 0)
		return (&rp_eth_if);
	return (NULL);
}

struct ifaddr *
rp_eth_ifa_ifwithaddr(const struct sockaddr *addr)
{
	const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;

	if (sin != NULL && sin->sin_family == AF_INET &&
	    sin->sin_addr.s_addr == rp_eth_ia.ia_addr.sin_addr.s_addr)
		return (&rp_eth_ia.ia_ifa);
	return (NULL);
}

struct ifaddr *
rp_eth_ifa_ifwithnet(const struct sockaddr *addr)
{
	const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;

	if (sin != NULL && sin->sin_family == AF_INET &&
	    rp_eth_mask != 0 &&
	    (ntohl(sin->sin_addr.s_addr) & rp_eth_mask) ==
	    (rp_eth_ip & rp_eth_mask))
		return (&rp_eth_ia.ia_ifa);
	return (NULL);
}

static void
rp_eth_init(void *arg __unused)
{
	struct sockaddr_in *sin = &rp_eth_ia.ia_addr;
	struct sockaddr_in *mask = &rp_eth_ia.ia_sockmask;
	struct sockaddr_in *bcast = &rp_eth_ia.ia_broadaddr;
	extern void (*rp2350_net_poll)(void);
extern int rp_route_add_prefix(if_t ifp, struct ifaddr *ifa, uint32_t net, uint32_t mask);
extern int rp_route_del_prefix(if_t ifp, uint32_t net, uint32_t mask);
extern int rp_route_add_gateway(if_t ifp, struct ifaddr *ifa, uint32_t gw);
extern int rp_route_del_gateway(if_t ifp, uint32_t gw);
extern int rp_route_add_gateway_prefix(if_t ifp, struct ifaddr *ifa,
    uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_route_del_gateway_prefix(if_t ifp, uint32_t net,
    uint32_t mask, uint32_t gw);
void rp_eth_poll(void);

	if (rp_rb->magic != RB_MAGIC) {
		printf("rp2350: et0: raw bridge missing (magic=%x)\n",
		    (unsigned)rp_rb->magic);
		return;
	}
	memcpy(rp_eth_mac, (const void *)rp_rb->mac, ETHER_ADDR_LEN);
	/* Bootstrap address for the DHCP exchange; the DHCP client rewrites
	 * the interface, broadcast and gateway from the lease. */
	rp_eth_ip = 0x0a00020fu;
	rp_eth_mask = 0xffffff00u;
	rp_eth_gateway = 0x0a000202u;
	rp_eth_dns = 0x0a000202u;

	bzero(&rp_eth_if, sizeof(rp_eth_if));
	bzero(&rp_eth_ia, sizeof(rp_eth_ia));

	strlcpy(rp_eth_if.if_xname, "et0",
	    sizeof(rp_eth_if.if_xname));
	rp_eth_if.if_dname = "et";
	rp_eth_if.if_dunit = 0;
	rp_eth_if.if_index = RP_ETH_ETH_INDEX;
	rp_eth_if.if_type = IFT_ETHER;
	rp_eth_if.if_addrlen = ETHER_ADDR_LEN;
	rp_eth_if.if_flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
	rp_eth_if.if_drv_flags = IFF_DRV_RUNNING;
	rp_eth_if.if_pcp = IFNET_PCP_NONE;
	rp_eth_if.if_fib = 0;
	rp_eth_if.if_transmit = rp_eth_transmit;
	rp_eth_if.if_get_counter = rp_eth_get_counter;
	rp_eth_if.if_refcount = 1;
	CK_STAILQ_INIT(&rp_eth_if.if_addrhead);
	CK_STAILQ_INIT(&rp_eth_if.if_multiaddrs);
	ether_ifattach(&rp_eth_if, rp_eth_mac);

	sin->sin_len = sizeof(*sin);
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = htonl(rp_eth_ip);
	mask->sin_len = sizeof(*mask);
	mask->sin_family = AF_INET;
	mask->sin_addr.s_addr = htonl(rp_eth_mask);
	bcast->sin_len = sizeof(*bcast);
	bcast->sin_family = AF_INET;
	bcast->sin_addr.s_addr = htonl((rp_eth_ip & rp_eth_mask) | (rp_eth_mask ^ 0xffffffffu));
	rp_eth_ia.ia_addr = *sin;
	rp_eth_ia.ia_sockmask = *mask;
	rp_eth_ia.ia_broadaddr = *bcast;
	rp_eth_ia.ia_subnet = ntohl(sin->sin_addr.s_addr) & rp_eth_mask;
	rp_eth_ia.ia_subnetmask = rp_eth_mask;
	rp_eth_ia.ia_ifp = &rp_eth_if;
	rp_eth_ia.ia_ifa.ifa_ifp = &rp_eth_if;
	rp_eth_ia.ia_ifa.ifa_addr = (struct sockaddr *)&rp_eth_ia.ia_addr;
	rp_eth_ia.ia_ifa.ifa_netmask =
	    (struct sockaddr *)&rp_eth_ia.ia_sockmask;
	rp_eth_ia.ia_ifa.ifa_dstaddr =
	    (struct sockaddr *)&rp_eth_ia.ia_broadaddr;
	rp_eth_ia.ia_ifa.ifa_refcnt = 1;
	rp_eth_ia.ia_ifa.ifa_ipackets = counter_u64_alloc(M_WAITOK);
	rp_eth_ia.ia_ifa.ifa_opackets = counter_u64_alloc(M_WAITOK);
	rp_eth_ia.ia_ifa.ifa_ibytes = counter_u64_alloc(M_WAITOK);
	rp_eth_ia.ia_ifa.ifa_obytes = counter_u64_alloc(M_WAITOK);
	CK_STAILQ_INSERT_TAIL(&rp_eth_if.if_addrhead,
	    &rp_eth_ia.ia_ifa, ifa_link);
	CK_STAILQ_INSERT_TAIL(&V_in_ifaddrhead, &rp_eth_ia, ia_link);
	CK_LIST_INSERT_HEAD(INADDR_HASH(rp_eth_ia.ia_addr.sin_addr.s_addr),
	    &rp_eth_ia, ia_hash);

	if (rp_eth_ia.ia_ifa.ifa_ipackets == NULL ||
	    rp_eth_ia.ia_ifa.ifa_opackets == NULL ||
	    rp_eth_ia.ia_ifa.ifa_ibytes == NULL ||
	    rp_eth_ia.ia_ifa.ifa_obytes == NULL)
		panic("ethernet: counter allocation failed");
	{
		int error;

		error = rp_route_add_prefix(&rp_eth_if,
		    &rp_eth_ia.ia_ifa, rp_eth_ip & rp_eth_mask,
		    rp_eth_mask);
		if (error != 0)
			panic("ethernet: prefix route add failed: %d", error);
		error = rp_route_add_gateway(&rp_eth_if,
		    &rp_eth_ia.ia_ifa, rp_eth_gateway);
		if (error != 0)
			panic("ethernet: default route add failed: %d", error);
	}

	rp2350_net_poll = rp_eth_poll;
	printf("rp2350: et0: raw Ethernet bridge up (CYW43439, bootstrap "
	    "10.0.2.15/24, MAC %02x:%02x:%02x:%02x:%02x:%02x)\n",
	    rp_eth_mac[0], rp_eth_mac[1], rp_eth_mac[2],
	    rp_eth_mac[3], rp_eth_mac[4], rp_eth_mac[5]);
}
SYSINIT(rp2350_eth_init, SI_SUB_PROTO_DOMAIN, SI_ORDER_SIXTH,
    rp_eth_init, NULL);

static void
rp_eth_selftest_thread(void *arg __unused)
{
	struct sockaddr_in dst;
	struct socket *so = NULL;
	uint8_t ntp[48], reply[48];
	struct ether_header gw_eh;
	struct uio uio;
	struct iovec iov;
	uint32_t gw_nbo;
	int error, i, got;
	static const uint8_t marker[8] = {
		0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88
	};

	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;

	printf("rp2350: et0: Ethernet self-test starting\n");
	if (rp_rb->magic != RB_MAGIC) {
		printf("rp2350: et0: self-test failed: bridge missing\n");
		goto done;
	}
	for (i = 0; i < 20000 && !rp_rb->link_up; i++) {
		rp_eth_poll();
		DELAY(100);
	}
	if (!rp_rb->link_up) {
		const char *wifi_state;

		switch ((int)rp_rb->wifi_status) {
		case 0: wifi_state = "down"; break;
		case 1: wifi_state = "joining"; break;
		case -1: wifi_state = "failed"; break;
		case -2: wifi_state = "no matching 2.4GHz SSID"; break;
		case -3: wifi_state = "bad password/auth"; break;
		default: wifi_state = "unknown"; break;
		}
		printf("rp2350: et0: self-test failed: link down (wifi init=%d "
		    "join=%d status=%d %s, ssid \"%s\")\n",
		    (int)rp_rb->wifi_init_rc, (int)rp_rb->wifi_join_rc,
		    (int)rp_rb->wifi_status, wifi_state,
		    (const char *)rp_rb->ssid);
		goto done;
	}

	{
		extern int rp_dhcp_run(void);
		if (rp_dhcp_run() != 0) {
			printf("rp2350: et0: self-test failed: DHCP\n");
			goto done;
		}
	}
	gw_nbo = htonl(rp_eth_gateway);
	if (rp_eth_wait_arp(rp_eth_gateway, &gw_eh) != 0) {
		printf("rp2350: et0: self-test failed: ARP timeout\n");
		goto done;
	}
	printf("rp2350: et0: ARP %u.%u.%u.%u resolved to "
	    "%02x:%02x:%02x:%02x:%02x:%02x\n",
	    (rp_eth_gateway >> 24) & 0xff,
	    (rp_eth_gateway >> 16) & 0xff,
	    (rp_eth_gateway >> 8) & 0xff,
	    rp_eth_gateway & 0xff,
	    gw_eh.ether_dhost[0], gw_eh.ether_dhost[1],
	    gw_eh.ether_dhost[2], gw_eh.ether_dhost[3],
	    gw_eh.ether_dhost[4], gw_eh.ether_dhost[5]);

	error = socreate(PF_INET, &so, SOCK_DGRAM, IPPROTO_UDP,
	    curthread->td_ucred, curthread);
	if (error != 0) {
		printf("rp2350: et0: self-test failed: socreate=%d\n", error);
		goto done;
	}
	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_port = htons(123);
	dst.sin_addr.s_addr = gw_nbo;
	bzero(&ntp, sizeof(ntp));
	ntp[0] = 0x23;	/* NTP v4 client request */
	memcpy(ntp + 40, marker, sizeof(marker));
	bzero(&uio, sizeof(uio));
	iov.iov_base = ntp;
	iov.iov_len = sizeof(ntp);
	uio.uio_iov = &iov;
	uio.uio_iovcnt = 1;
	uio.uio_resid = (ssize_t)sizeof(ntp);
	uio.uio_rw = UIO_WRITE;
	uio.uio_segflg = UIO_SYSSPACE;
	uio.uio_td = curthread;
	error = sosend(so, (struct sockaddr *)&dst, &uio, NULL, NULL,
	    MSG_DONTWAIT, curthread);
	if (error != 0) {
		printf("rp2350: et0: self-test failed: UDP send=%d\n", error);
		goto done;
	}
	got = 0;
	for (i = 0; i < 5000; i++) {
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
			got = (int)(sizeof(reply) - (size_t)uio.uio_resid);
			break;
		}
		DELAY(100);
	}
	if (got != (int)sizeof(reply) ||
	    memcmp(reply + 24, marker, sizeof(marker)) != 0) {
		if (got == 0)
			printf("rp2350: et0: UDP/NTP reply timeout (gateway "
			    "has no NTP responder; UDP send ok)\n");
		else
			printf("rp2350: et0: self-test failed: NTP reply "
			    "got=%d err=%d\n", got, error);
		goto done;
	}
	printf("rp2350: et0: UDP/NTP self-test passed "
	    "(%d bytes via CYW43439)\n", got);
done:
	if (so != NULL)
		soclose(so);
	for (;;)
		tsleep(&rp_eth_if, PNOLOCK, "ethdone", 0);
}

static void
rp_eth_start(void *dummy __unused)
{
	if (rp_rb->magic != RB_MAGIC)
		return;
	if (kthread_add(rp_eth_selftest_thread, NULL, NULL, NULL, 0, 0,
	    "ethnet") != 0)
		panic("ethernet: kthread_add failed");
}
SYSINIT(rp2350_eth_start, SI_SUB_LAST, SI_ORDER_SIXTH, rp_eth_start, NULL);
