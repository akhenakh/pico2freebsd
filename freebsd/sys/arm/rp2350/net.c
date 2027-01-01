/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Minimal FreeBSD ifnet/loopback/RX dispatch glue and a
 * loopback networking self-test for the real imported FreeBSD
 * mbuf/socket/netinet/TCP/UDP stack on the Cortex-M33.
 *
 * The full FreeBSD net/if.c, route and ARP layers are not imported yet;
 * this file supplies only the dataplane pieces that loopback needs: a
 * static lo0 ifnet/in_ifaddr, one fib4 nexthop, synchronous netisr delivery
 * to ip_input(), and portable Internet checksums.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/stdarg.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>
#include <sys/counter.h>
#include <sys/jail.h>
#include <sys/hhook.h>

#include <net/if.h>
#include <net/if_var.h>
#include <net/if_private.h>
#include <net/if_types.h>
#include <net/if_llatbl.h>
#include <net/if_arp.h>
#include <net/if_dl.h>
#include <net/pfil.h>
#include <net/route.h>
#include <net/route/nhop.h>
#include <net/route/route_var.h>
#include <net/route/route_ctl.h>
#include <net/netisr.h>
#include <netinet/in.h>
#include <netinet/in_systm.h>
#include <netinet/in_var.h>
#include <netinet/in_pcb.h>
#include <netinet/in_rss.h>
#include <netinet/ip.h>
#include <netinet/ip_var.h>
#include <netinet/ip_encap.h>
#include <netinet/tcp_var.h>
#include <netinet/udp_var.h>
#include <netinet/if_ether.h>
#include <netinet/ip_carp.h>

MALLOC_DEFINE(M_IFADDR, "ifaddr", "interface address");

struct ifnethead ifnet;
struct ifgrouphead ifg_head;
struct ifnet *loif;
static struct ifnet rp_loif;
static struct in_ifaddr rp_lo_ia;
struct hhook_head *ipsec_hhh_in[HHOOK_IPSEC_COUNT];
struct hhook_head *ipsec_hhh_out[HHOOK_IPSEC_COUNT];
epoch_t net_epoch_preempt;

/* Optional-subsystem hook pointers referenced by in.c; none installed. */
int	(*carp_master_p)(struct ifaddr *);
int	(*carp_attach_p)(struct ifaddr *, int);
void	(*carp_detach_p)(struct ifaddr *, bool);
int	(*carp_iamatch_p)(struct ifaddr *, uint8_t **);
#ifndef RP2350_NET_ETHERNET
bool	(*bridge_member_ifaddrs_p)(void);
#endif

extern struct domain inetdomain;
extern void ip_input(struct mbuf *);

/* ---- minimal jail/prison and credentials for kernel-originated sockets ---- */
struct prison prison0 = {
	.pr_id = 0,
	.pr_name = "0",
	.pr_ref = 1,
	.pr_uref = 1,
	.pr_path = "/",
	.pr_securelevel = -1,
	.pr_state = PRISON_STATE_ALIVE,
	.pr_childmax = 0,
	.pr_flags = PR_HOST,
	.pr_allow = PR_ALLOW_PRISON0,
};

static struct ucred rp_net_cred;

void
rp_net_cred_init(void)
{
	bzero(&rp_net_cred, sizeof(rp_net_cred));
	rp_net_cred.cr_ref = 1;
	rp_net_cred.cr_users = 1;
	rp_net_cred.cr_uid = 0;
	rp_net_cred.cr_ruid = 0;
	rp_net_cred.cr_svuid = 0;
	rp_net_cred.cr_gid = 0;
	rp_net_cred.cr_rgid = 0;
	rp_net_cred.cr_svgid = 0;
	rp_net_cred.cr_ngroups = 1;
	rp_net_cred.cr_agroups = CRED_SMALLGROUPS_NB;
	rp_net_cred.cr_groups = rp_net_cred.cr_smallgroups;
	rp_net_cred.cr_smallgroups[0] = 0;
	rp_net_cred.cr_prison = &prison0;
}

struct ucred *
crhold(struct ucred *cr)
{
	if (cr != NULL)
		atomic_add_long(&cr->cr_ref, 1);
	return (cr);
}

void
crfree(struct ucred *cr)
{
	if (cr != NULL)
		atomic_subtract_long(&cr->cr_ref, 1);
}

int
cr_cansee(struct ucred *u1 __unused, struct ucred *u2 __unused)
{
	return (0);
}

int
cr_canseeinpcb(struct ucred *cred __unused, struct inpcb *inp __unused)
{
	return (0);
}

void
cru2x(struct ucred *cr, struct xucred *xcr)
{
	bzero(xcr, sizeof(*xcr));
	xcr->cr_version = XUCRED_VERSION;
	xcr->cr_uid = cr->cr_uid;
	xcr->cr_gid = cr->cr_gid;
	xcr->cr_ngroups = 1;
	xcr->cr_groups[0] = cr->cr_gid;
}

int
priv_check_cred(struct ucred *cred __unused, int priv __unused)
{
	return (0);
}

bool
jailed_without_vnet(struct ucred *cred __unused)
{
	return (false);
}

bool
prison_flag(struct ucred *cred, unsigned flag)
{
	return (cred != NULL && cred->cr_prison != NULL &&
	    (cred->cr_prison->pr_flags & flag) != 0);
}

int
prison_check_af(struct ucred *cred __unused, int af __unused)
{
	return (0);
}

int
prison_if(struct ucred *cred __unused, const struct sockaddr *sa __unused)
{
	return (0);
}

bool
prison_equal_ip4(struct prison *pr1, struct prison *pr2)
{
	return (pr1 == pr2);
}

int
prison_get_ip4(struct ucred *cred __unused, struct in_addr *ia __unused)
{
	return (0);
}

bool
prison_saddrsel_ip4(struct ucred *cred __unused, struct in_addr *ia __unused)
{
	return (true);
}

int
prison_local_ip4(struct ucred *cred __unused, struct in_addr *ia __unused)
{
	return (0);
}

int
prison_remote_ip4(struct ucred *cred __unused, struct in_addr *ia __unused)
{
	return (0);
}

int
prison_check_ip4(const struct ucred *cred __unused,
    const struct in_addr *ia __unused)
{
	return (0);
}

int
prison_check_ip4_locked(const struct prison *pr __unused,
    const struct in_addr *ia __unused)
{
	return (0);
}

/* ---- pfil / hhook / RSS no-op support ---- */
static struct _pfil_head rp_pfil_heads[4];
static int rp_pfil_next;

pfil_head_t
pfil_head_register(struct pfil_head_args *args __unused)
{
	if (rp_pfil_next >= (int)(sizeof(rp_pfil_heads) /
	    sizeof(rp_pfil_heads[0])))
		return (NULL);
	bzero(&rp_pfil_heads[rp_pfil_next], sizeof(rp_pfil_heads[0]));
	return ((pfil_head_t)&rp_pfil_heads[rp_pfil_next++]);
}

void
pfil_head_unregister(pfil_head_t head __unused)
{
}

int
pfil_mbuf_in(struct pfil_head *head __unused, struct mbuf **mp __unused,
    struct ifnet *ifp __unused, struct inpcb *inp __unused)
{
	return (PFIL_PASS);
}

int
pfil_mbuf_out(struct pfil_head *head __unused, struct mbuf **mp __unused,
    struct ifnet *ifp __unused, struct inpcb *inp __unused)
{
	return (PFIL_PASS);
}

int
pfil_mbuf_fwd(struct pfil_head *head __unused, struct mbuf **mp __unused,
    struct ifnet *ifp __unused, struct inpcb *inp __unused)
{
	return (PFIL_PASS);
}

int
hhook_head_register(int32_t hhook_type __unused, int32_t hhook_id __unused,
    struct hhook_head **hhh, uint32_t flags __unused)
{
	if (hhh != NULL)
		*hhh = NULL;
	return (0);
}

int
hhook_head_deregister(struct hhook_head *hhh __unused)
{
	return (0);
}

int
rss_proto_software_hash_v4(struct in_addr s, struct in_addr d, u_short sp,
    u_short dp, int proto, uint32_t *hashval, uint32_t *hashtype)
{
	uint32_t h;

	h = s.s_addr ^ (d.s_addr << 1) ^ ((uint32_t)sp << 16) ^ dp;
	h ^= (uint32_t)proto * 2654435761u;
	if (hashval != NULL)
		*hashval = h;
	if (hashtype != NULL)
		*hashtype = 0;
	return (0);
}

/* ---- netisr: deferred software RX queue on the cooperative core ----
 * Loopback output must not re-enter ip_input()/tcp_input() while the sender
 * still holds its inpcb lock or before tcp_output() has advanced snd_max;
 * real FreeBSD also defers this work to netisr.  A small ring queue is
 * drained from the selftest poll loop and from cpu_idle().
 */
#define	RP_NET_RXQ_SIZE	64
struct rp_net_rxent {
	u_int proto;
	struct mbuf *m;
};
static struct rp_net_rxent rp_net_rxq[RP_NET_RXQ_SIZE];
static u_int rp_net_rxq_head, rp_net_rxq_tail;
static volatile int rp_net_rxq_draining;
static const struct netisr_handler *rp_netisr_handlers[16];
/* Deterministic single-packet loss hook for the TCP retransmit selftest. */
static volatile int rp_net_drop_next_ip;
static volatile int rp_net_dropped_ip;

static void
rp_net_rxq_enqueue(u_int proto, struct mbuf *m)
{
	u_int next = (rp_net_rxq_tail + 1) % RP_NET_RXQ_SIZE;

	if ((proto == NETISR_IP || proto == NETISR_IP_DIRECT) &&
	    rp_net_drop_next_ip > 0) {
		rp_net_drop_next_ip--;
		rp_net_dropped_ip++;
		m_freem(m);
		return;
	}
	if (next == rp_net_rxq_head) {
		m_freem(m);
		return;
	}
	rp_net_rxq[rp_net_rxq_tail].proto = proto;
	rp_net_rxq[rp_net_rxq_tail].m = m;
	rp_net_rxq_tail = next;
}

void
rp_netisr_drain(void)
{
	struct rp_net_rxent e;

	if (rp_net_rxq_draining)
		return;
	rp_net_rxq_draining = 1;
	while (rp_net_rxq_head != rp_net_rxq_tail) {
		e = rp_net_rxq[rp_net_rxq_head];
		rp_net_rxq_head = (rp_net_rxq_head + 1) % RP_NET_RXQ_SIZE;
		if (e.proto == NETISR_IP || e.proto == NETISR_IP_DIRECT)
			ip_input(e.m);
		else if (e.proto < nitems(rp_netisr_handlers) &&
		    rp_netisr_handlers[e.proto] != NULL &&
		    rp_netisr_handlers[e.proto]->nh_handler != NULL)
			rp_netisr_handlers[e.proto]->nh_handler(e.m);
		else
			m_freem(e.m);
	}
	rp_net_rxq_draining = 0;
}

int
netisr_queue(u_int proto, struct mbuf *m)
{
	rp_net_rxq_enqueue(proto, m);
	return (0);
}

int
netisr_queue_src(u_int proto, uintptr_t source __unused, struct mbuf *m)
{
	return (netisr_queue(proto, m));
}

int
netisr_dispatch(u_int proto, struct mbuf *m)
{
	return (netisr_queue(proto, m));
}

int
netisr_dispatch_src(u_int proto, uintptr_t source __unused, struct mbuf *m)
{
	return (netisr_queue(proto, m));
}

void
netisr_register(const struct netisr_handler *nhp)
{
	if (nhp != NULL && nhp->nh_proto < nitems(rp_netisr_handlers))
		rp_netisr_handlers[nhp->nh_proto] = nhp;
}

void
netisr_unregister(const struct netisr_handler *nhp)
{
	if (nhp != NULL && nhp->nh_proto < nitems(rp_netisr_handlers) &&
	    rp_netisr_handlers[nhp->nh_proto] == nhp)
		rp_netisr_handlers[nhp->nh_proto] = NULL;
}

void
netisr_getqdrops(const struct netisr_handler *nhp __unused,
    u_int64_t *qdropsp)
{
	if (qdropsp != NULL)
		*qdropsp = 0;
}

void
netisr_getqlimit(const struct netisr_handler *nhp __unused, u_int *qlimitp)
{
	if (qlimitp != NULL)
		*qlimitp = 256;
}

int
netisr_setqlimit(const struct netisr_handler *nhp __unused, u_int qlimit __unused)
{
	return (0);
}

void
netisr_clearqdrops(const struct netisr_handler *nhp __unused)
{
}

u_int
netisr_default_flow2cpu(u_int flowid __unused)
{
	return (0);
}

/* ---- ifnet/ifaddr minimal support for lo0 ---- */
static uint64_t
rp_if_get_counter(if_t ifp __unused, ift_counter cnt __unused)
{
	return (0);
}

static int
rp_lo_output(struct ifnet *ifp __unused, struct mbuf *m,
    const struct sockaddr *dst __unused, struct route *ro __unused)
{
	M_ASSERTPKTHDR(m);
	return (if_simloop(loif, m, AF_INET, 0));
}

int
if_simloop(if_t ifp, struct mbuf *m, int af, int hlen __unused)
{
	M_ASSERTPKTHDR(m);
	m->m_pkthdr.rcvif = ifp;
	if (af != AF_INET) {
		m_freem(m);
		return (EAFNOSUPPORT);
	}
	netisr_queue(NETISR_IP, m);
	return (0);
}

if_t
ifnet_byindex(u_int idx)
{
#ifdef RP2350_NET_ETHERNET
	extern if_t rp_eth_ifbyindex(u_int idx);
	if (idx == 2)
		return (rp_eth_ifbyindex(idx));
#endif
	return (idx == 1 ? loif : NULL);
}

if_t
ifnet_byindex_ref(u_int idx)
{
	if_t ifp = ifnet_byindex(idx);
	if (ifp != NULL)
		if_ref(ifp);
	return (ifp);
}

if_t
ifnet_byindexgen(uint16_t idx, uint16_t gen __unused)
{
	return (ifnet_byindex(idx));
}

void
if_ref(if_t ifp)
{
	if (ifp != NULL)
		atomic_add_int(&ifp->if_refcount, 1);
}

bool
if_try_ref(if_t ifp)
{
	if (ifp == NULL || ifp->if_refcount <= 0)
		return (false);
	atomic_add_int(&ifp->if_refcount, 1);
	return (true);
}

void
if_rele(if_t ifp)
{
	if (ifp != NULL)
		atomic_subtract_int(&ifp->if_refcount, 1);
}

u_int
if_getfib(if_t ifp)
{
	return (ifp != NULL ? ifp->if_fib : 0);
}

if_t
ifunit(const char *name)
{
	if (name != NULL && strncmp(name, "lo", 2) == 0)
		return (loif);
#ifdef RP2350_NET_ETHERNET
	{
		extern if_t rp_eth_unit(const char *name);
		if_t ifp = rp_eth_unit(name);
		if (ifp != NULL)
			return (ifp);
	}
#endif
	return (NULL);
}

const char *
if_name(if_t ifp)
{
	return (ifp != NULL ? ifp->if_xname : "?");
}

struct sockaddr_dl *
link_init_sdl(struct ifnet *ifp, struct sockaddr *paddr, u_char iftype)
{
	struct sockaddr_dl *sdl;

	sdl = (struct sockaddr_dl *)paddr;
	memset(sdl, 0, sizeof(struct sockaddr_dl));
	sdl->sdl_len = sizeof(struct sockaddr_dl);
	sdl->sdl_family = AF_LINK;
	sdl->sdl_index = ifp->if_index;
	sdl->sdl_type = iftype;
	return (sdl);
}

extern void *in_domifattach(struct ifnet *ifp);
int rp_route_add_prefix(if_t ifp, struct ifaddr *ifa, uint32_t net, uint32_t mask);

void
if_attach(struct ifnet *ifp)
{
	struct ifaddr *ifa;
	struct sockaddr_dl *sdl;
	unsigned ifasize, masklen, namelen, socksize;

	IF_AFDATA_LOCK_INIT(ifp);
	namelen = strlen(ifp->if_xname);
	masklen = offsetof(struct sockaddr_dl, sdl_data[0]) + IFNAMSIZ;
	socksize = masklen + ifp->if_addrlen;
	if (socksize < sizeof(*sdl))
		socksize = sizeof(*sdl);
	socksize = roundup2(socksize, sizeof(long));
	ifasize = sizeof(*ifa) + 2 * socksize;
	ifa = ifa_alloc(ifasize, M_WAITOK);
	sdl = (struct sockaddr_dl *)(ifa + 1);
	sdl->sdl_len = socksize;
	sdl->sdl_family = AF_LINK;
	bcopy(ifp->if_xname, sdl->sdl_data, namelen);
	sdl->sdl_nlen = namelen;
	sdl->sdl_index = ifp->if_index;
	sdl->sdl_type = ifp->if_type;
	ifp->if_addr = ifa;
	ifa->ifa_ifp = ifp;
	ifa->ifa_addr = (struct sockaddr *)sdl;
	sdl = (struct sockaddr_dl *)((caddr_t)sdl + socksize);
	ifa->ifa_netmask = (struct sockaddr *)sdl;
	sdl->sdl_len = masklen;
	while (namelen != 0)
		sdl->sdl_data[--namelen] = 0xff;
	CK_STAILQ_INSERT_HEAD(&ifp->if_addrhead, ifa, ifa_link);
	ifp->if_broadcastaddr = NULL;
	if (ifp->if_type == IFT_ETHER)
		ifp->if_hw_addr = malloc(ifp->if_addrlen, M_IFADDR,
		    M_WAITOK | M_ZERO);
	ifp->if_afdata[AF_INET] = in_domifattach(ifp);
	ifp->if_afdata_initialized = 2;
	CK_STAILQ_INSERT_TAIL(&ifnet, ifp, if_link);
}

/* ---- port helper: install kernel routes through the imported RIB ---- */
int
rp_route_add_prefix(if_t ifp, struct ifaddr *ifa, uint32_t net, uint32_t mask)
{
	struct sockaddr_in dst, nm;
	struct sockaddr_dl_short sdl;
	struct rt_addrinfo info;
	struct rib_cmd_info rc;
	struct epoch_tracker et;
	int error;

	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_addr.s_addr = htonl(net & mask);
	bzero(&nm, sizeof(nm));
	nm.sin_len = sizeof(nm);
	nm.sin_family = AF_INET;
	nm.sin_addr.s_addr = htonl(mask);
	bzero(&sdl, sizeof(sdl));
	sdl.sdl_family = AF_LINK;
	sdl.sdl_len = sizeof(sdl);
	sdl.sdl_index = ifp->if_index;
	sdl.sdl_type = ifp->if_type;
	bzero(&info, sizeof(info));
	info.rti_ifp = ifp;
	info.rti_ifa = ifa;
	info.rti_flags = RTF_PINNED |
	    (mask == 0xffffffffu ? RTF_HOST : 0);
	info.rti_info[RTAX_DST] = (struct sockaddr *)&dst;
	info.rti_info[RTAX_NETMASK] =
	    mask == 0xffffffffu ? NULL : (struct sockaddr *)&nm;
	info.rti_info[RTAX_GATEWAY] = (struct sockaddr *)&sdl;
	NET_EPOCH_ENTER(et);
	error = rib_add_route(ifp->if_fib, &info, &rc);
	NET_EPOCH_EXIT(et);
	return (error == EEXIST ? 0 : error);
}

int
rp_route_del_prefix(if_t ifp, uint32_t net, uint32_t mask)
{
	struct sockaddr_in dst;
	struct rib_cmd_info rc;
	struct epoch_tracker et;
	int plen, error;

	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_addr.s_addr = htonl(net & mask);
	plen = __builtin_popcount(mask);
	NET_EPOCH_ENTER(et);
	error = rib_del_route_px(ifp->if_fib, (struct sockaddr *)&dst, plen,
	    NULL, NULL, RTM_F_FORCE, &rc);
	NET_EPOCH_EXIT(et);
	return (error == ESRCH || error == ENOENT ? 0 : error);
}

int
rp_route_add_gateway_prefix(if_t ifp, struct ifaddr *ifa, uint32_t net,
    uint32_t mask, uint32_t gw)
{
	struct sockaddr_in dst, nm, gate;
	struct rt_addrinfo info;
	struct rib_cmd_info rc;
	struct epoch_tracker et;
	int error;

	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_addr.s_addr = htonl(net & mask);
	bzero(&nm, sizeof(nm));
	nm.sin_len = sizeof(nm);
	nm.sin_family = AF_INET;
	nm.sin_addr.s_addr = htonl(mask);
	bzero(&gate, sizeof(gate));
	gate.sin_len = sizeof(gate);
	gate.sin_family = AF_INET;
	gate.sin_addr.s_addr = htonl(gw);
	bzero(&info, sizeof(info));
	info.rti_ifp = ifp;
	info.rti_ifa = ifa;
	info.rti_flags = RTF_UP | RTF_GATEWAY | RTF_STATIC |
	    (mask == 0xffffffffu ? RTF_HOST : 0);
	info.rti_info[RTAX_DST] = (struct sockaddr *)&dst;
	info.rti_info[RTAX_NETMASK] =
	    mask == 0xffffffffu ? NULL : (struct sockaddr *)&nm;
	info.rti_info[RTAX_GATEWAY] = (struct sockaddr *)&gate;
	NET_EPOCH_ENTER(et);
	error = rib_add_route(ifp->if_fib, &info, &rc);
	NET_EPOCH_EXIT(et);
	return (error == EEXIST ? 0 : error);
}

int
rp_route_del_gateway_prefix(if_t ifp, uint32_t net, uint32_t mask,
    uint32_t gw)
{
	struct sockaddr_in dst, gate;
	struct rib_cmd_info rc;
	struct epoch_tracker et;
	int error, plen;

	bzero(&dst, sizeof(dst));
	dst.sin_len = sizeof(dst);
	dst.sin_family = AF_INET;
	dst.sin_addr.s_addr = htonl(net & mask);
	plen = __builtin_popcount(mask);
	bzero(&gate, sizeof(gate));
	gate.sin_len = sizeof(gate);
	gate.sin_family = AF_INET;
	gate.sin_addr.s_addr = htonl(gw);
	NET_EPOCH_ENTER(et);
	if (gw != 0)
		error = rib_del_route_px_gw(ifp->if_fib,
		    (struct sockaddr *)&dst, plen,
		    (const struct sockaddr *)&gate, RTM_F_FORCE, &rc);
	else
		error = rib_del_route_px(ifp->if_fib,
		    (struct sockaddr *)&dst, plen, NULL, NULL,
		    RTM_F_FORCE, &rc);
	NET_EPOCH_EXIT(et);
	return (error == ESRCH || error == ENOENT ? 0 : error);
}

int
rp_route_add_gateway(if_t ifp, struct ifaddr *ifa, uint32_t gw)
{
	return (rp_route_add_gateway_prefix(ifp, ifa, 0, 0, gw));
}

int
rp_route_del_gateway(if_t ifp, uint32_t gw)
{
	return (rp_route_del_gateway_prefix(ifp, 0, 0, gw));
}

int
if_printf(if_t ifp, const char *fmt, ...)
{
	va_list ap;

	printf("%s: ", ifp != NULL ? ifp->if_xname : "?");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	return (0);
}

void
if_inc_counter(if_t ifp __unused, ift_counter cnt __unused, int64_t inc __unused)
{
}

uint64_t
if_get_counter_default(if_t ifp __unused, ift_counter cnt __unused)
{
	return (0);
}

void
if_setgetcounterfn(if_t ifp, if_get_counter_t fn)
{
	ifp->if_get_counter = fn;
}

struct ifaddr *
ifa_alloc(size_t size, int flags)
{
	struct ifaddr *ifa;

	ifa = malloc(size, M_IFADDR, flags | M_ZERO);
	if (ifa != NULL)
		ifa->ifa_refcnt = 1;
	return (ifa);
}

void
ifa_free(struct ifaddr *ifa)
{
	if (ifa == NULL)
		return;
	if (atomic_fetchadd_int(&ifa->ifa_refcnt, -1) == 1) {
		counter_u64_free(ifa->ifa_opackets);
		counter_u64_free(ifa->ifa_ipackets);
		counter_u64_free(ifa->ifa_obytes);
		counter_u64_free(ifa->ifa_ibytes);
		free(ifa, M_IFADDR);
	}
}

void
ifa_ref(struct ifaddr *ifa)
{
	if (ifa != NULL)
		atomic_add_int(&ifa->ifa_refcnt, 1);
}

int
ifa_try_ref(struct ifaddr *ifa)
{
	if (ifa == NULL)
		return (0);
	atomic_add_int(&ifa->ifa_refcnt, 1);
	return (1);
}

static int
rp_sin_equal(const struct sockaddr *sa, const struct sockaddr_in *sin)
{
	const struct sockaddr_in *a = (const struct sockaddr_in *)sa;
	return (a != NULL && a->sin_family == AF_INET &&
	    a->sin_addr.s_addr == sin->sin_addr.s_addr);
}

struct ifaddr *
ifa_ifwithaddr_fib(const struct sockaddr *addr, int fibnum __unused)
{
	if (addr == NULL)
		return (NULL);
	if (rp_sin_equal(addr, &rp_lo_ia.ia_addr))
		return (&rp_lo_ia.ia_ifa);
#ifdef RP2350_NET_ETHERNET
	{
		extern struct ifaddr *rp_eth_ifa_ifwithaddr(
		    const struct sockaddr *addr);
		struct ifaddr *ifa = rp_eth_ifa_ifwithaddr(addr);
		if (ifa != NULL)
			return (ifa);
	}
#endif
	return (NULL);
}

struct ifaddr *
ifa_ifwithaddr(const struct sockaddr *addr)
{
	return (ifa_ifwithaddr_fib(addr, 0));
}

int
ifa_ifwithaddr_check(const struct sockaddr *addr)
{
	return (ifa_ifwithaddr(addr) != NULL);
}

int
ifa_ifwithaddr_fib_check(const struct sockaddr *addr, int fibnum)
{
	return (ifa_ifwithaddr_fib(addr, fibnum) != NULL);
}

struct ifaddr *
ifa_ifwithnet(const struct sockaddr *addr, int ignore __unused, int fibnum __unused)
{
	const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;

	if (sin == NULL || sin->sin_family != AF_INET)
		return (NULL);
	if ((ntohl(sin->sin_addr.s_addr) & 0xff000000u) == 0x7f000000u)
		return (&rp_lo_ia.ia_ifa);
#ifdef RP2350_NET_ETHERNET
	{
		extern struct ifaddr *rp_eth_ifa_ifwithnet(
		    const struct sockaddr *addr);
		struct ifaddr *ifa = rp_eth_ifa_ifwithnet(addr);
		if (ifa != NULL)
			return (ifa);
	}
#endif
	return (NULL);
}

struct ifaddr *
ifa_ifwithdstaddr(const struct sockaddr *addr __unused, int fibnum __unused)
{
	return (NULL);
}

struct ifaddr *
ifa_ifwithbroadaddr(const struct sockaddr *addr __unused, int fibnum __unused)
{
	return (NULL);
}

struct ifaddr *
ifaof_ifpforaddr(const struct sockaddr *addr __unused, if_t ifp)
{
	return (ifp == loif ? &rp_lo_ia.ia_ifa : NULL);
}

int
if_addmulti(if_t ifp __unused, struct sockaddr *sa __unused,
    struct ifmultiaddr **ifmap __unused)
{
	return (EOPNOTSUPP);
}

int
if_delmulti(if_t ifp __unused, struct sockaddr *sa __unused)
{
	return (EOPNOTSUPP);
}

void
if_delmulti_ifma(struct ifmultiaddr *ifma __unused)
{
}

void
if_delmulti_ifma_flags(struct ifmultiaddr *ifma __unused, int flags __unused)
{
}

void
if_freemulti(struct ifmultiaddr *ifma __unused)
{
}

struct mbuf *
ip_tryforward(struct mbuf *m)
{
	return (m);
}

int
encap4_input(struct mbuf **mp __unused, int *offp __unused, int proto __unused)
{
	return (0);
}

#ifndef RP2350_NET_ETHERNET
void
arprequest(struct ifnet *ifp __unused, const struct in_addr *src __unused,
    const struct in_addr *dst __unused, u_char *lladdr __unused)
{
}
#endif

/* ---- portable Internet checksums (little-endian Cortex-M33) ---- */
static u_short
rp_cksum_words_finish(uint32_t sum)
{
	while ((sum >> 16) != 0)
		sum = (sum & 0xffff) + (sum >> 16);
	return ((u_short)~sum);
}

static uint32_t
rp_cksum_bytes(const uint8_t *p, int len, int *oddp, uint32_t sum)
{
	int i;

	for (i = 0; i < len; i++) {
		if (*oddp < 0)
			*oddp = p[i];
		else {
			sum += (uint32_t)*oddp | ((uint32_t)p[i] << 8);
			*oddp = -1;
		}
	}
	return (sum);
}

u_int
in_cksum_hdr(const struct ip *ip)
{
	uint32_t sum = 0;
	int odd = -1;

	sum = rp_cksum_bytes((const uint8_t *)ip, sizeof(struct ip), &odd,
	    sum);
	if (odd >= 0)
		sum += (uint32_t)odd;
	return ((u_int)rp_cksum_words_finish(sum));
}

u_short
in_cksum_skip(struct mbuf *m, int len, int skip)
{
	uint32_t sum = 0;
	int odd = -1;
	int remaining = len - skip;

	while (m != NULL && remaining > 0) {
		const uint8_t *p = mtod(m, const uint8_t *);
		int mlen = m->m_len;

		if (skip > 0) {
			if (skip >= mlen) {
				skip -= mlen;
				m = m->m_next;
				continue;
			}
			p += skip;
			mlen -= skip;
			skip = 0;
		}
		if (mlen > remaining)
			mlen = remaining;
		sum = rp_cksum_bytes(p, mlen, &odd, sum);
		remaining -= mlen;
		m = m->m_next;
	}
	if (odd >= 0)
		sum += (uint32_t)odd;
	return (rp_cksum_words_finish(sum));
}

u_int
in_cksum(struct mbuf *m, int len)
{
	return ((u_int)in_cksum_skip(m, len, 0));
}

/* ---- Loopback bring-up ---- */
static void
rp_net_init(void *arg __unused)
{
	struct sockaddr_in *sin = &rp_lo_ia.ia_addr;
	struct sockaddr_in *mask = &rp_lo_ia.ia_sockmask;
	int err;

	extern void (*rp2350_net_poll)(void);
	extern void rp_netisr_drain(void);
	extern int tcp_sendspace, tcp_recvspace;
	extern u_long sb_max;

	rp_net_cred_init();
	/* RP2350 socket buffers: keep TCP memory bounded in the 520 KiB
	 * SRAM budget while leaving room for interactive SSH and shells. */
	sb_max = 65536;
	tcp_sendspace = 16384;
	tcp_recvspace = 32768;
	rp2350_net_poll = rp_netisr_drain;
	thread0.td_ucred = &rp_net_cred;
	thread0.td_realucred = &rp_net_cred;
	proc0.p_ucred = &rp_net_cred;

	bzero(&rp_loif, sizeof(rp_loif));
	bzero(&rp_lo_ia, sizeof(rp_lo_ia));
	CK_STAILQ_INIT(&ifnet);
	CK_STAILQ_INIT(&ifg_head);

	loif = &rp_loif;
	strlcpy(loif->if_xname, "lo0", sizeof(loif->if_xname));
	loif->if_dname = "lo";
	loif->if_dunit = 0;
	loif->if_index = 1;
	loif->if_type = IFT_LOOP;
	loif->if_mtu = 16384;
	loif->if_flags = IFF_UP | IFF_LOOPBACK | IFF_MULTICAST;
	loif->if_fib = 0;
	loif->if_output = rp_lo_output;
	loif->if_get_counter = rp_if_get_counter;
	loif->if_refcount = 1;
	CK_STAILQ_INIT(&loif->if_addrhead);
	CK_STAILQ_INIT(&loif->if_multiaddrs);
	CK_STAILQ_INSERT_TAIL(&ifnet, loif, if_link);

	sin->sin_len = sizeof(*sin);
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	mask->sin_len = sizeof(*mask);
	mask->sin_family = AF_INET;
	mask->sin_addr.s_addr = htonl(0xff000000u);
	rp_lo_ia.ia_addr = *sin;
	rp_lo_ia.ia_sockmask = *mask;
	rp_lo_ia.ia_subnet = ntohl(sin->sin_addr.s_addr);
	rp_lo_ia.ia_subnetmask = 0xff000000u;
	rp_lo_ia.ia_ifp = loif;
	rp_lo_ia.ia_ifa.ifa_ifp = loif;
	rp_lo_ia.ia_ifa.ifa_addr = (struct sockaddr *)&rp_lo_ia.ia_addr;
	rp_lo_ia.ia_ifa.ifa_netmask = (struct sockaddr *)&rp_lo_ia.ia_sockmask;
	rp_lo_ia.ia_ifa.ifa_dstaddr = (struct sockaddr *)&rp_lo_ia.ia_dstaddr;
	rp_lo_ia.ia_ifa.ifa_refcnt = 1;
	rp_lo_ia.ia_ifa.ifa_ipackets = counter_u64_alloc(M_WAITOK);
	rp_lo_ia.ia_ifa.ifa_opackets = counter_u64_alloc(M_WAITOK);
	rp_lo_ia.ia_ifa.ifa_ibytes = counter_u64_alloc(M_WAITOK);
	rp_lo_ia.ia_ifa.ifa_obytes = counter_u64_alloc(M_WAITOK);
	if (rp_lo_ia.ia_ifa.ifa_ipackets == NULL ||
	    rp_lo_ia.ia_ifa.ifa_opackets == NULL ||
	    rp_lo_ia.ia_ifa.ifa_ibytes == NULL ||
	    rp_lo_ia.ia_ifa.ifa_obytes == NULL)
		panic("net: counter allocation failed");
	CK_STAILQ_INSERT_TAIL(&loif->if_addrhead, &rp_lo_ia.ia_ifa, ifa_link);
	CK_STAILQ_INSERT_TAIL(&V_in_ifaddrhead, &rp_lo_ia, ia_link);
	CK_LIST_INSERT_HEAD(INADDR_HASH(rp_lo_ia.ia_addr.sin_addr.s_addr),
	    &rp_lo_ia, ia_hash);
	err = rp_route_add_prefix(loif, &rp_lo_ia.ia_ifa,
	    0x7f000000u, 0xff000000u);
	if (err != 0)
		panic("net: lo0 route add failed: %d", err);

	printf("rp2350: lo0: up, loopback 127.0.0.1/8 (FreeBSD mbuf/socket/netinet)\n");
}
SYSINIT(rp2350_net_init, SI_SUB_PROTO_DOMAIN, SI_ORDER_FIFTH,
    rp_net_init, NULL);

static void
rp_net_epoch_init(void *arg __unused)
{
	net_epoch_preempt = epoch_alloc("Net preemptible", EPOCH_PREEMPT);
}
SYSINIT(rp2350_net_epoch, SI_SUB_EPOCH, SI_ORDER_ANY, rp_net_epoch_init, NULL);

/* ---- TCP and UDP loopback self-test ---- */
static const char rp_net_tcp_msg[] = "FreeBSD mbuf/netinet loopback TCP ok";
static const char rp_net_tcp_reply[] = "accepted over lo0";
static const char rp_net_udp_msg[] = "FreeBSD mbuf/netinet loopback UDP ok";
static const char rp_net_retx_msg[] = "FreeBSD TCP retransmit probe";
#define	RP_NET_STRESS_LEN	4096
static inline uint8_t
rp_net_stress_byte(size_t i)
{
	return ((uint8_t)((i * 7 + 3) & 0xff));
}

static void
rp_net_uio_init(struct uio *uio, struct iovec *iov, void *buf, size_t n,
    int rw)
{
	bzero(uio, sizeof(*uio));
	iov->iov_base = buf;
	iov->iov_len = n;
	uio->uio_iov = iov;
	uio->uio_iovcnt = 1;
	uio->uio_offset = 0;
	uio->uio_resid = (ssize_t)n;
	uio->uio_rw = rw;
	uio->uio_segflg = UIO_SYSSPACE;
	uio->uio_td = curthread;
}

static int
rp_net_send(struct socket *so, const char *buf, size_t len,
    struct sockaddr *addr, int flags)
{
	struct uio uio;
	struct iovec iov;

	rp_net_uio_init(&uio, &iov, (void *)(uintptr_t)buf, len, UIO_WRITE);
	return (sosend(so, addr, &uio, NULL, NULL, flags, curthread));
}

static int
rp_net_recv(struct socket *so, char *buf, size_t len, int flags)
{
	struct uio uio;
	struct iovec iov;

	rp_net_uio_init(&uio, &iov, buf, len, UIO_READ);
	return (soreceive(so, NULL, &uio, NULL, NULL, &flags));
}

static int
rp_net_tcp_test(void)
{
	struct sockaddr_in sin, peer;
	struct socket *lso = NULL, *cso = NULL, *aso = NULL;
	char rbuf[64];
	uint16_t cport;
	unsigned old_mtu;
	uint8_t *stress_chunk = NULL;
	int old_rexmit, error, i;

	printf("rp2350: TCP loopback self-test starting\n");
	{
		extern int tcp_rexmit_initial;

		old_mtu = loif->if_mtu;
		old_rexmit = tcp_rexmit_initial;
		/* Smaller segments for the stress path and a short RTO so the
		 * packet-loss retransmit test stays quick in virtual time. */
		loif->if_mtu = 1500;
		tcp_rexmit_initial = hz / 10;
		if (tcp_rexmit_initial < 1)
			tcp_rexmit_initial = 1;
	}
	error = socreate(PF_INET, &lso, SOCK_STREAM, IPPROTO_TCP,
	    &rp_net_cred, curthread);
	if (error != 0) {
		printf("rp2350: TCP socreate(listen) failed: %d\n", error);
		return (error);
	}
	bzero(&sin, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(12345);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	error = sobind(lso, (struct sockaddr *)&sin, curthread);
	if (error == 0)
		error = solisten(lso, 4, curthread);
	if (error != 0) {
		printf("rp2350: TCP bind/listen failed: %d\n", error);
		goto done;
	}

	error = socreate(PF_INET, &cso, SOCK_STREAM, IPPROTO_TCP,
	    &rp_net_cred, curthread);
	if (error != 0) {
		printf("rp2350: TCP socreate(client) failed: %d\n", error);
		return (error);
	}
	error = soconnect(cso, (struct sockaddr *)&sin, curthread);
	if (error != 0) {
		printf("rp2350: TCP connect failed: %d\n", error);
		goto done;
	}
	rp_netisr_drain();
	for (i = 0; i < 1000; i++) {
		rp_netisr_drain();
		SOCK_LOCK(lso);
		if (!TAILQ_EMPTY(&lso->sol_comp)) {
			error = solisten_dequeue(lso, &aso, 0);
			break;
		}
		SOCK_UNLOCK(lso);
		DELAY(100);
	}
	if (aso == NULL) {
		printf("rp2350: TCP accept queue empty\n");
		error = ETIMEDOUT;
		goto done;
	}
	if (error != 0) {
		printf("rp2350: TCP solisten_dequeue failed: %d\n", error);
		goto done;
	}

	cport = sotoinpcb(cso)->inp_lport;
	error = rp_net_send(cso, rp_net_tcp_msg, sizeof(rp_net_tcp_msg),
	    NULL, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: TCP send failed: %d\n", error);
		goto done;
	}
	rp_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	error = rp_net_recv(aso, rbuf, sizeof(rbuf), MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: TCP server recv failed: %d\n", error);
		goto done;
	}
	if (strcmp(rbuf, rp_net_tcp_msg) != 0) {
		printf("rp2350: TCP data mismatch: '%s'\n", rbuf);
		error = EIO;
		goto done;
	}
	error = rp_net_send(aso, rp_net_tcp_reply, sizeof(rp_net_tcp_reply),
	    NULL, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: TCP reply send failed: %d\n", error);
		goto done;
	}
	rp_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	error = rp_net_recv(cso, rbuf, sizeof(rbuf), MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: TCP client recv failed: %d\n", error);
		goto done;
	}
	if (strcmp(rbuf, rp_net_tcp_reply) != 0) {
		printf("rp2350: TCP reply mismatch: '%s'\n", rbuf);
		error = EIO;
		goto done;
	}

	bzero(&peer, sizeof(peer));
	peer.sin_len = sizeof(peer);
	error = soaccept(aso, (struct sockaddr *)&peer);
	if (error != 0 || peer.sin_family != AF_INET ||
	    peer.sin_addr.s_addr != sin.sin_addr.s_addr ||
	    peer.sin_port != cport) {
		printf("rp2350: TCP soaccept failed: %d family=%d port=%u\n",
		    error, peer.sin_family, ntohs(peer.sin_port));
		error = error != 0 ? error : EINVAL;
		goto done;
	}
	printf("rp2350: TCP loopback self-test passed (%u bytes)\n",
	    (unsigned)sizeof(rp_net_tcp_msg));

	/* Stream stress: 4 KiB over a 1500 MTU loopback, multiple segments. */
	{
		struct uio suio;
		struct iovec siov;
		uint8_t *buf;
		size_t sent = 0, gotbytes = 0;
		int spins = 0, mismatch = 0;

		stress_chunk = malloc(RP_NET_STRESS_LEN, M_TEMP,
		    M_WAITOK | M_ZERO);
		buf = stress_chunk;
		for (i = 0; i < RP_NET_STRESS_LEN; i++)
			buf[i] = rp_net_stress_byte((size_t)i);
		while (sent < RP_NET_STRESS_LEN && spins++ < 20000) {
			size_t want = RP_NET_STRESS_LEN - sent;
			int flags = MSG_DONTWAIT;

			rp_net_uio_init(&suio, &siov, buf + sent, want,
			    UIO_WRITE);
			error = sosend(cso, NULL, &suio, NULL, NULL,
			    flags, curthread);
			if (error == 0) {
				size_t n = want - (size_t)suio.uio_resid;
				sent += n;
				if (n == 0)
					break;
			} else if (error != EWOULDBLOCK && error != EAGAIN) {
				break;
			}
			rp_netisr_drain();
		}
		if (error != 0 || sent != RP_NET_STRESS_LEN) {
			printf("rp2350: TCP stress send failed sent=%u err=%d\n",
			    (unsigned)sent, error);
			error = EIO;
			goto done;
		}
		spins = 0;
		while (gotbytes < RP_NET_STRESS_LEN && spins++ < 20000) {
			struct uio ruio;
			struct iovec riov;
			size_t want = RP_NET_STRESS_LEN - gotbytes;
			int flags = MSG_DONTWAIT;

			rp_netisr_drain();
			rp_net_uio_init(&ruio, &riov, buf, want, UIO_READ);
			flags = MSG_DONTWAIT;
			error = soreceive(aso, NULL, &ruio, NULL, NULL,
			    &flags);
			if (error == 0) {
				size_t n = want - (size_t)ruio.uio_resid;
				for (size_t j = 0; j < n; j++) {
					if (buf[j] !=
					    rp_net_stress_byte(gotbytes + j))
						mismatch = 1;
				}
				gotbytes += n;
			} else if (error == EWOULDBLOCK || error == EAGAIN) {
				DELAY(100);
			} else {
				break;
			}
		}
		if (error != 0 && error != EWOULDBLOCK && error != EAGAIN) {
			printf("rp2350: TCP stress recv failed err=%d\n",
			    error);
			error = EIO;
			goto done;
		}
		if (gotbytes != RP_NET_STRESS_LEN || mismatch) {
			printf("rp2350: TCP stress mismatch got=%u\n",
			    (unsigned)gotbytes);
			error = EIO;
			goto done;
		}
		rp_netisr_drain();
	}
	/* Retransmit: drop the first data segment and wait for RTO recovery. */
	{
		extern counter_u64_t tcpstat[];
		counter_u64_t *rexp;
		uint64_t rex_before = 0, rex_after = 0;
		int dropped_before = rp_net_dropped_ip;
		int got = 0;
		int flags;

		rexp = &tcpstat[offsetof(struct tcpstat, tcps_sndrexmitpack) /
		    sizeof(uint64_t)];
		if (*rexp != 0)
			rex_before = counter_u64_fetch(*rexp);
		rp_net_drop_next_ip = 1;
		error = rp_net_send(cso, rp_net_retx_msg,
		    sizeof(rp_net_retx_msg), NULL, MSG_DONTWAIT);
		if (error != 0) {
			printf("rp2350: TCP retransmit send failed err=%d\n",
			    error);
			error = EIO;
			goto done;
		}
		rp_netisr_drain();
		for (i = 0; i < 1000; i++) {
			struct uio ruio;
			struct iovec riov;

			rp_netisr_drain();
			bzero(rbuf, sizeof(rbuf));
			rp_net_uio_init(&ruio, &riov, rbuf, sizeof(rbuf),
			    UIO_READ);
			flags = MSG_DONTWAIT;
			error = soreceive(aso, NULL, &ruio, NULL, NULL,
			    &flags);
			if (error == 0) {
				got = (int)(sizeof(rbuf) - (size_t)ruio.uio_resid);
				break;
			}
			if (error != EWOULDBLOCK && error != EAGAIN) {
				printf("rp2350: TCP retransmit recv err=%d\n",
				    error);
				error = EIO;
				goto done;
			}
			tsleep(&rp_net_rxq, PNOLOCK, "tcprtx", 1);
		}
		rp_net_drop_next_ip = 0;
		if (got != (int)sizeof(rp_net_retx_msg) ||
		    memcmp(rbuf, rp_net_retx_msg, sizeof(rp_net_retx_msg)) != 0) {
			printf("rp2350: TCP retransmit timeout got=%d drop=%d\n",
			    got, rp_net_dropped_ip - dropped_before);
			error = ETIMEDOUT;
			goto done;
		}
		if (rp_net_dropped_ip == dropped_before) {
			printf("rp2350: TCP retransmit drop hook missed\n");
			error = EIO;
			goto done;
		}
		if (rexp != NULL && *rexp != 0) {
			rex_after = counter_u64_fetch(*rexp);
			if (rex_after <= rex_before) {
				printf("rp2350: TCP retransmit counter "
				    "did not advance (%llu)\n",
				    (unsigned long long)rex_after);
				error = EIO;
				goto done;
			}
		}
		rp_netisr_drain();
		printf("rp2350: TCP retransmit/stress self-test passed "
		    "(%u bytes, 1 drop, rexmit %llu)\n",
		    RP_NET_STRESS_LEN,
		    (unsigned long long)(rex_after - rex_before));
	}
	error = 0;
done:
	if (stress_chunk != NULL)
		free(stress_chunk, M_TEMP);
	rp_net_drop_next_ip = 0;
	loif->if_mtu = old_mtu;
	{
		extern int tcp_rexmit_initial;
		tcp_rexmit_initial = old_rexmit;
	}
	if (lso != NULL)
		soclose(lso);
	if (cso != NULL)
		soclose(cso);
	if (aso != NULL)
		soclose(aso);
	return (error);
}

static int
rp_net_udp_test(void)
{
	struct sockaddr_in sin;
	struct socket *sso = NULL, *cso = NULL;
	char rbuf[64];
	int error;

	printf("rp2350: UDP loopback self-test starting\n");
	error = socreate(PF_INET, &sso, SOCK_DGRAM, IPPROTO_UDP,
	    &rp_net_cred, curthread);
	if (error != 0) {
		printf("rp2350: UDP socreate(server) failed: %d\n", error);
		return (error);
	}
	bzero(&sin, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(12346);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	error = sobind(sso, (struct sockaddr *)&sin, curthread);
	if (error != 0) {
		printf("rp2350: UDP bind failed: %d\n", error);
		goto done;
	}
	error = socreate(PF_INET, &cso, SOCK_DGRAM, IPPROTO_UDP,
	    &rp_net_cred, curthread);
	if (error != 0) {
		printf("rp2350: UDP socreate(client) failed: %d\n", error);
		return (error);
	}

	error = rp_net_send(cso, rp_net_udp_msg, sizeof(rp_net_udp_msg),
	    (struct sockaddr *)&sin, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: UDP send failed: %d\n", error);
		goto done;
	}
	rp_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	{
		struct uio uio;
		struct iovec iov;
		int flags = MSG_DONTWAIT;

		rp_net_uio_init(&uio, &iov, rbuf, sizeof(rbuf), UIO_READ);
		error = soreceive(sso, NULL, &uio, NULL, NULL, &flags);
	}
	if (error != 0) {
		printf("rp2350: UDP recv failed: %d\n", error);
		goto done;
	}
	if (strcmp(rbuf, rp_net_udp_msg) != 0) {
		printf("rp2350: UDP data mismatch: '%s'\n", rbuf);
		error = EIO;
		goto done;
	}
	printf("rp2350: UDP loopback self-test passed (%u bytes)\n",
	    (unsigned)sizeof(rp_net_udp_msg));
	error = 0;
done:
	if (sso != NULL)
		soclose(sso);
	if (cso != NULL)
		soclose(cso);
	return (error);
}

static void
rp_net_test_thread(void *arg __unused)
{
	int tcp_error, udp_error;

	/* Kernel threads do not inherit a credential from thread0. */
	curthread->td_ucred = &rp_net_cred;
	curthread->td_realucred = &rp_net_cred;

	DELAY(20000);
	tcp_error = rp_net_tcp_test();
	udp_error = rp_net_udp_test();
	if (tcp_error == 0 && udp_error == 0) {
		printf("rp2350: mbuf/socket/netinet loopback self-test passed\n");
	} else {
		printf("rp2350: loopback self-test failed (tcp=%d udp=%d)\n",
		    tcp_error, udp_error);
	}
	for (;;)
		tsleep(&rp_net_cred, PNOLOCK, "netdone", 0);
}

static void
rp_net_start(void *dummy __unused)
{
	if (kthread_add(rp_net_test_thread, NULL, NULL, NULL, 0, 0,
	    "netinit") != 0)
		panic("net: kthread_add failed");
}
SYSINIT(rp2350_net_start, SI_SUB_LAST, SI_ORDER_FIFTH, rp_net_start, NULL);
