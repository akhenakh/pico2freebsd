/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Raw Ethernet bridge between the FreeBSD network stack on
 * core 0 and the CYW43439 Wi-Fi driver on core 1.  The core-1 image runs no
 * lwIP/SSH; it exchanges bare Ethernet frames through the shared-SRAM rings
 * defined in src/rawbridge_abi.h.
 *
 * This file supplies the minimal port Ethernet ifnet and ARP cache needed
 * to drive the real FreeBSD IPv4/UDP/TCP stack over that link; full FreeBSD
 * ethernet/ARP/route code is still not imported.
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
#include <net/ethernet.h>
#include <net/route.h>
#include <net/route/nhop.h>
#include <net/netisr.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <netinet/in_pcb.h>
#include <netinet/ip.h>
#include <netinet/ip_var.h>
#include <netinet/tcp_var.h>
#include <netinet/udp_var.h>

#include "rawbridge_abi.h"
#include "rawbridge_addrs.h"

#define	RP_ETH_ETH_INDEX	2
#define	RP_ETH_ARP_CACHE	8

struct rp_eth_arp_ent {
	uint32_t ip_nbo;
	uint8_t mac[6];
	int valid;
};

static struct rb_shared * const rp_rb =
    (struct rb_shared *)(uintptr_t)RP_RAWBRIDGE_ADDR;
static struct ifnet rp_eth_if;
static struct in_ifaddr rp_eth_ia;
static struct nhop_object rp_eth_nhop_direct;
static struct nhop_object rp_eth_nhop_gw;
static uint8_t rp_eth_mac[ETHER_ADDR_LEN];
static struct rp_eth_arp_ent rp_eth_arp[RP_ETH_ARP_CACHE];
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
rp_eth_arp_lookup(uint32_t ip_nbo, uint8_t mac[ETHER_ADDR_LEN])
{
	int i;

	for (i = 0; i < RP_ETH_ARP_CACHE; i++) {
		if (rp_eth_arp[i].valid && rp_eth_arp[i].ip_nbo == ip_nbo) {
			if (mac != NULL)
				memcpy(mac, rp_eth_arp[i].mac, ETHER_ADDR_LEN);
			return (1);
		}
	}
	return (0);
}

static void
rp_eth_arp_learn(uint32_t ip_nbo, const uint8_t mac[ETHER_ADDR_LEN])
{
	int i, free_slot = -1;

	for (i = 0; i < RP_ETH_ARP_CACHE; i++) {
		if (rp_eth_arp[i].valid && rp_eth_arp[i].ip_nbo == ip_nbo)
			break;
		if (free_slot < 0 && !rp_eth_arp[i].valid)
			free_slot = i;
	}
	if (i == RP_ETH_ARP_CACHE) {
		i = free_slot >= 0 ? free_slot : 0;
		rp_eth_arp[i].ip_nbo = ip_nbo;
		rp_eth_arp[i].valid = 1;
	}
	memcpy(rp_eth_arp[i].mac, mac, ETHER_ADDR_LEN);
}

static int
rp_eth_tx_frame(const void *buf, uint32_t len)
{
	struct rb_ring *tx = &rp_rb->tx;
	struct rb_slot *slot;
	uint32_t tail, next;

	if (len < ETHER_HDR_LEN || len > RB_FRAME_MAX) {
		rp_rb->tx_dropped++;
		return (EINVAL);
	}
	rp_eth_dmb();
	tail = tx->tail;
	next = tail + 1;
	if (next - tx->head > RB_RING_SLOTS) {
		rp_rb->tx_dropped++;
		return (ENOBUFS);
	}
	slot = &tx->slots[tail % RB_RING_SLOTS];
	slot->len = len;
	memcpy((void *)slot->data, buf, len);
	rp_eth_dmb();
	tx->tail = next;
	rp_eth_dmb();
	rp_eth_sev();
	return (0);
}

static void
rp_eth_send_arp_request(uint32_t target_nbo)
{
	uint8_t frame[ETHER_HDR_LEN + 28];
	uint32_t local_nbo = htonl(rp_eth_ip);

	bzero(frame, sizeof(frame));
	memset(frame, 0xff, ETHER_ADDR_LEN);
	memcpy(frame + 6, rp_eth_mac, ETHER_ADDR_LEN);
	frame[12] = 0x08;
	frame[13] = 0x06;
	frame[14] = 0x00;
	frame[15] = 0x01;
	frame[16] = 0x08;
	frame[17] = 0x00;
	frame[18] = 6;
	frame[19] = 4;
	frame[20] = 0x00;
	frame[21] = 0x01;
	memcpy(frame + 22, rp_eth_mac, ETHER_ADDR_LEN);
	memcpy(frame + 28, &local_nbo, 4);
	memcpy(frame + 38, &target_nbo, 4);
	(void)rp_eth_tx_frame(frame, sizeof(frame));
}

static void
rp_eth_send_arp_reply(const uint8_t dst_mac[ETHER_ADDR_LEN],
    uint32_t dst_ip_nbo)
{
	uint8_t frame[ETHER_HDR_LEN + 28];
	uint32_t local_nbo = htonl(rp_eth_ip);

	bzero(frame, sizeof(frame));
	memcpy(frame, dst_mac, ETHER_ADDR_LEN);
	memcpy(frame + 6, rp_eth_mac, ETHER_ADDR_LEN);
	frame[12] = 0x08;
	frame[13] = 0x06;
	frame[14] = 0x00;
	frame[15] = 0x01;
	frame[16] = 0x08;
	frame[17] = 0x00;
	frame[18] = 6;
	frame[19] = 4;
	frame[20] = 0x00;
	frame[21] = 0x02;
	memcpy(frame + 22, rp_eth_mac, ETHER_ADDR_LEN);
	memcpy(frame + 28, &local_nbo, 4);
	memcpy(frame + 32, dst_mac, ETHER_ADDR_LEN);
	memcpy(frame + 38, &dst_ip_nbo, 4);
	(void)rp_eth_tx_frame(frame, sizeof(frame));
}

static int
rp_eth_output(struct ifnet *ifp __unused, struct mbuf *m,
    const struct sockaddr *dst, struct route *ro __unused)
{
	const struct sockaddr_in *sin = (const struct sockaddr_in *)dst;
	struct ether_header *eh;
	uint8_t dst_mac[ETHER_ADDR_LEN];
	uint32_t len;
	int error;

	if (dst->sa_family != AF_INET) {
		m_freem(m);
		return (EAFNOSUPPORT);
	}
	{
		uint32_t h = ntohl(sin->sin_addr.s_addr);
		uint32_t bcast = (rp_eth_ip & rp_eth_mask) |
		    (rp_eth_mask ^ 0xffffffffu);

		if (h == 0xffffffffu || h == bcast) {
			memset(dst_mac, 0xff, ETHER_ADDR_LEN);
		} else if (!rp_eth_arp_lookup(sin->sin_addr.s_addr, dst_mac)) {
			rp_eth_send_arp_request(sin->sin_addr.s_addr);
			m_freem(m);
			return (EHOSTUNREACH);
		}
	}
	M_PREPEND(m, sizeof(struct ether_header), M_NOWAIT);
	if (m == NULL)
		return (ENOBUFS);
	eh = mtod(m, struct ether_header *);
	memcpy(eh->ether_dhost, dst_mac, ETHER_ADDR_LEN);
	memcpy(eh->ether_shost, rp_eth_mac, ETHER_ADDR_LEN);
	eh->ether_type = htons(ETHERTYPE_IP);
	len = m->m_pkthdr.len;
	if (len > RB_FRAME_MAX) {
		m_freem(m);
		return (EMSGSIZE);
	}
	{
		struct rb_ring *tx = &rp_rb->tx;
		struct rb_slot *slot;
		uint32_t tail, next;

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
	}
	error = 0;
	m_freem(m);
	return (error);
}

static void
rp_eth_arp_input(struct mbuf *m)
{
	uint8_t *frame = mtod(m, uint8_t *);
	uint8_t *p = frame + ETHER_HDR_LEN;
	uint32_t spa_nbo, tpa_nbo;
	uint32_t local_nbo = htonl(rp_eth_ip);
	uint16_t op;

	if (m->m_pkthdr.len < ETHER_HDR_LEN + 28)
		return;
	op = ((uint16_t)p[6] << 8) | p[7];
	memcpy(&spa_nbo, p + 14, 4);
	memcpy(&tpa_nbo, p + 24, 4);
	if (spa_nbo != 0)
		rp_eth_arp_learn(spa_nbo, p + 8);
	if (op == 1 && tpa_nbo == local_nbo)
		rp_eth_send_arp_reply(p + 8, spa_nbo);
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
		uint8_t *frame;
		uint16_t ethertype;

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
		frame = mtod(m, uint8_t *);
		ethertype = ((uint16_t)frame[12] << 8) | frame[13];
		counter_u64_add(rp_eth_ia.ia_ifa.ifa_ipackets, 1);
		counter_u64_add(rp_eth_ia.ia_ifa.ifa_ibytes, len);
		if (ethertype == ETHERTYPE_ARP) {
			rp_eth_arp_input(m);
			m_freem(m);
		} else if (ethertype == ETHERTYPE_IP) {
			m_adj(m, ETHER_HDR_LEN);
			netisr_queue(NETISR_IP, m);
		} else {
			m_freem(m);
		}
	}
}

void
rp_eth_poll(void)
{
	rp_eth_bridge_poll_rx();
	rp_netisr_drain();
}

/* Hooks called from net.c for the non-loopback interface/address. */
struct nhop_object *
rp_eth_fib4_lookup(struct in_addr dst)
{
	uint32_t h = ntohl(dst.s_addr);

	if (h == 0xffffffffu || h == 0 ||
	    (rp_eth_mask != 0 &&
	    (h & rp_eth_mask) == (rp_eth_ip & rp_eth_mask)) ||
	    h == ((rp_eth_ip & rp_eth_mask) |
	    (rp_eth_mask ^ 0xffffffffu))) {
		if (rp_eth_nhop_direct.nh_ifp != NULL)
			return (&rp_eth_nhop_direct);
	}
	if (rp_eth_nhop_gw.nh_ifp != NULL)
		return (&rp_eth_nhop_gw);
	return (NULL);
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

int
rp_eth_arp_dump(char *out, size_t cap)
{
	size_t used = 0;
	int i;

	if (cap == 0)
		return (0);
	out[0] = '\0';
	for (i = 0; i < RP_ETH_ARP_CACHE; i++) {
		uint32_t ip;
		int n;
		if (!rp_eth_arp[i].valid)
			continue;
		ip = ntohl(rp_eth_arp[i].ip_nbo);
		n = snprintf(out + used, cap - used,
		    "%u.%u.%u.%u %02x:%02x:%02x:%02x:%02x:%02x\n",
		    (ip >> 24) & 0xff, (ip >> 16) & 0xff,
		    (ip >> 8) & 0xff, ip & 0xff,
		    rp_eth_arp[i].mac[0], rp_eth_arp[i].mac[1],
		    rp_eth_arp[i].mac[2], rp_eth_arp[i].mac[3],
		    rp_eth_arp[i].mac[4], rp_eth_arp[i].mac[5]);
		if (n < 0 || (size_t)n >= cap - used)
			break;
		used += (size_t)n;
	}
	return ((int)used);
}

int
rp_eth_route_dump(char *out, size_t cap)
{
	uint32_t net = rp_eth_ip & rp_eth_mask;
	uint32_t bcast = net | (rp_eth_mask ^ 0xffffffffu);
	uint32_t gw = rp_eth_gateway;
	int n;

	if (cap == 0)
		return (0);
	if (rp_eth_dhcp_bound)
		n = snprintf(out, cap,
		    "destination        gateway            netmask\n"
		    "%u.%u.%u.%u/24   link#2            0x%08x\n"
		    "%u.%u.%u.%u      link#2            broadcast\n"
		    "default            %u.%u.%u.%u      et0 (dhcp)\n",
		    (net >> 24) & 0xff, (net >> 16) & 0xff,
		    (net >> 8) & 0xff, net & 0xff,
		    (unsigned)rp_eth_mask,
		    (bcast >> 24) & 0xff, (bcast >> 16) & 0xff,
		    (bcast >> 8) & 0xff, bcast & 0xff,
		    (gw >> 24) & 0xff, (gw >> 16) & 0xff,
		    (gw >> 8) & 0xff, gw & 0xff);
	else
		n = snprintf(out, cap, "no IPv4 routes (DHCP pending)\n");
	if (n < 0)
		n = 0;
	if ((size_t)n >= cap)
		n = (int)cap - 1;
	return (n);
}

int
rp_eth_ntp_query(char *out, size_t cap)
{
	struct sockaddr_in dst;
	struct socket *so = NULL;
	uint8_t ntp[48], reply[48];
	uint8_t gw_mac[ETHER_ADDR_LEN];
	struct uio uio;
	struct iovec iov;
	uint32_t gw;
	int error = 0, i, got = 0;

	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;
	if (rp_eth_gateway == 0 || !rp_eth_dhcp_bound)
		return (snprintf(out, cap, "ntp: no gateway/lease\n"));
	gw = htonl(rp_eth_gateway);
	rp_eth_send_arp_request(gw);
	for (i = 0; i < 5000 && !rp_eth_arp_lookup(gw, gw_mac); i++) {
		rp_eth_poll();
		DELAY(100);
	}
	if (!rp_eth_arp_lookup(gw, gw_mac))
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
	uint64_t ips = 0, tcps = 0, udps = 0;
	counter_u64_t *ipsp = NULL, *tcpsp = NULL, *udpsp = NULL;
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
		if (*ipsp != 0)
			ips = counter_u64_fetch(*ipsp);
		if (*tcpsp != 0)
			tcps = counter_u64_fetch(*tcpsp);
		if (*udpsp != 0)
			udps = counter_u64_fetch(*udpsp);
	}
	n = snprintf(out, cap,
	    "et0: in=%u out=%u tx_drop=%u rx_drop=%u link=%s\n"
	    "ip %u.%u.%u.%u/24 gw %u.%u.%u.%u dns %u.%u.%u.%u dhcp=%s\n"
	    "inet: ip=%llu tcp_conn=%llu udp_in=%llu (FreeBSD counters)\n",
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

	if (mask == 0)
		mask = 0xffffff00u;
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
	((struct sockaddr_in *)&rp_eth_nhop_gw.gw_sa)->sin_addr.s_addr =
	    htonl(gateway);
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
	bzero(&rp_eth_nhop_direct, sizeof(rp_eth_nhop_direct));
	bzero(&rp_eth_nhop_gw, sizeof(rp_eth_nhop_gw));

	strlcpy(rp_eth_if.if_xname, "et0",
	    sizeof(rp_eth_if.if_xname));
	rp_eth_if.if_dname = "et";
	rp_eth_if.if_dunit = 0;
	rp_eth_if.if_index = RP_ETH_ETH_INDEX;
	rp_eth_if.if_type = IFT_ETHER;
	rp_eth_if.if_addrlen = ETHER_ADDR_LEN;
	rp_eth_if.if_hdrlen = ETHER_HDR_LEN;
	rp_eth_if.if_mtu = 1500;
	rp_eth_if.if_flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST;
	rp_eth_if.if_fib = 0;
	rp_eth_if.if_output = rp_eth_output;
	rp_eth_if.if_get_counter = rp_eth_get_counter;
	rp_eth_if.if_refcount = 1;
	CK_STAILQ_INIT(&rp_eth_if.if_addrhead);
	CK_STAILQ_INIT(&rp_eth_if.if_multiaddrs);
	CK_STAILQ_INSERT_TAIL(&ifnet, &rp_eth_if, if_link);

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

	rp_eth_nhop_direct.nh_ifp = &rp_eth_if;
	rp_eth_nhop_direct.nh_aifp = &rp_eth_if;
	rp_eth_nhop_direct.nh_ifa = &rp_eth_ia.ia_ifa;
	rp_eth_nhop_direct.nh_mtu = 1500;
	rp_eth_nhop_direct.nh_flags = 0;
	rp_eth_nhop_direct.nh_pksent = counter_u64_alloc(M_WAITOK);

	rp_eth_nhop_gw.nh_ifp = &rp_eth_if;
	rp_eth_nhop_gw.nh_aifp = &rp_eth_if;
	rp_eth_nhop_gw.nh_ifa = &rp_eth_ia.ia_ifa;
	rp_eth_nhop_gw.nh_mtu = 1500;
	rp_eth_nhop_gw.nh_flags = NHF_GATEWAY;
	rp_eth_nhop_gw.gw_sa.sa_family = AF_INET;
	rp_eth_nhop_gw.gw_sa.sa_len = sizeof(struct sockaddr_in);
	((struct sockaddr_in *)&rp_eth_nhop_gw.gw_sa)->sin_addr.s_addr =
	    htonl(rp_eth_gateway);
	rp_eth_nhop_gw.nh_pksent = counter_u64_alloc(M_WAITOK);
	if (rp_eth_nhop_direct.nh_pksent == NULL ||
	    rp_eth_nhop_gw.nh_pksent == NULL ||
	    rp_eth_ia.ia_ifa.ifa_ipackets == NULL ||
	    rp_eth_ia.ia_ifa.ifa_opackets == NULL ||
	    rp_eth_ia.ia_ifa.ifa_ibytes == NULL ||
	    rp_eth_ia.ia_ifa.ifa_obytes == NULL)
		panic("ethernet: counter allocation failed");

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
	uint8_t gw_mac[ETHER_ADDR_LEN];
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
	for (i = 0; i < 5000 && !rp_rb->link_up; i++) {
		rp_eth_poll();
		DELAY(100);
	}
	if (!rp_rb->link_up) {
		printf("rp2350: et0: self-test failed: link down\n");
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
	rp_eth_send_arp_request(gw_nbo);
	for (i = 0; i < 5000 && !rp_eth_arp_lookup(gw_nbo, gw_mac); i++) {
		rp_eth_poll();
		DELAY(100);
	}
	if (!rp_eth_arp_lookup(gw_nbo, gw_mac)) {
		printf("rp2350: et0: self-test failed: ARP timeout\n");
		goto done;
	}
	printf("rp2350: et0: ARP 10.0.2.2 resolved to "
	    "%02x:%02x:%02x:%02x:%02x:%02x\n",
	    gw_mac[0], gw_mac[1], gw_mac[2], gw_mac[3], gw_mac[4], gw_mac[5]);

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
		printf("rp2350: et0: self-test failed: NTP reply got=%d err=%d\n",
		    got, error);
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
