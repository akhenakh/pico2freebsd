/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Milestone M6a: minimal FreeBSD ifnet/loopback/RX dispatch glue and a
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
static struct nhop_object rp_lo_nhop;
static struct rib_head rp_rib_head;
struct hhook_head *ipsec_hhh_in[HHOOK_IPSEC_COUNT];
struct hhook_head *ipsec_hhh_out[HHOOK_IPSEC_COUNT];
epoch_t net_epoch_preempt;

VNET_DEFINE(uint32_t, _rt_numfibs) = 1;
VNET_DEFINE(u_int, rt_add_addr_allfibs) = 0;

/* Optional-subsystem hook pointers referenced by in.c; none installed. */
int	(*carp_master_p)(struct ifaddr *);
int	(*carp_attach_p)(struct ifaddr *, int);
void	(*carp_detach_p)(struct ifaddr *, bool);
int	(*carp_iamatch_p)(struct ifaddr *, uint8_t **);
bool	(*bridge_member_ifaddrs_p)(void);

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

static struct ucred rp_m6_cred;

void
rp_m6_cred_init(void)
{
	bzero(&rp_m6_cred, sizeof(rp_m6_cred));
	rp_m6_cred.cr_ref = 1;
	rp_m6_cred.cr_users = 1;
	rp_m6_cred.cr_uid = 0;
	rp_m6_cred.cr_ruid = 0;
	rp_m6_cred.cr_svuid = 0;
	rp_m6_cred.cr_gid = 0;
	rp_m6_cred.cr_rgid = 0;
	rp_m6_cred.cr_svgid = 0;
	rp_m6_cred.cr_ngroups = 1;
	rp_m6_cred.cr_agroups = CRED_SMALLGROUPS_NB;
	rp_m6_cred.cr_groups = rp_m6_cred.cr_smallgroups;
	rp_m6_cred.cr_smallgroups[0] = 0;
	rp_m6_cred.cr_prison = &prison0;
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
#define	RP_M6_RXQ_SIZE	64
struct rp_m6_rxent {
	u_int proto;
	struct mbuf *m;
};
static struct rp_m6_rxent rp_m6_rxq[RP_M6_RXQ_SIZE];
static u_int rp_m6_rxq_head, rp_m6_rxq_tail;
static volatile int rp_m6_rxq_draining;

static void
rp_m6_rxq_enqueue(u_int proto, struct mbuf *m)
{
	u_int next = (rp_m6_rxq_tail + 1) % RP_M6_RXQ_SIZE;

	if (next == rp_m6_rxq_head) {
		m_freem(m);
		return;
	}
	rp_m6_rxq[rp_m6_rxq_tail].proto = proto;
	rp_m6_rxq[rp_m6_rxq_tail].m = m;
	rp_m6_rxq_tail = next;
}

void
rp_m6_netisr_drain(void)
{
	struct rp_m6_rxent e;

	if (rp_m6_rxq_draining)
		return;
	rp_m6_rxq_draining = 1;
	while (rp_m6_rxq_head != rp_m6_rxq_tail) {
		e = rp_m6_rxq[rp_m6_rxq_head];
		rp_m6_rxq_head = (rp_m6_rxq_head + 1) % RP_M6_RXQ_SIZE;
		if (e.proto == NETISR_IP || e.proto == NETISR_IP_DIRECT)
			ip_input(e.m);
		else
			m_freem(e.m);
	}
	rp_m6_rxq_draining = 0;
}

int
netisr_queue(u_int proto, struct mbuf *m)
{
	rp_m6_rxq_enqueue(proto, m);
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
netisr_register(const struct netisr_handler *nhp __unused)
{
}

void
netisr_unregister(const struct netisr_handler *nhp __unused)
{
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
#ifdef RP2350_M6B_NET
	extern if_t rp_m6b_ifbyindex(u_int idx);
	if (idx == 2)
		return (rp_m6b_ifbyindex(idx));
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
	return (NULL);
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
	if (ifa != NULL)
		free(ifa, M_IFADDR);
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
#ifdef RP2350_M6B_NET
	{
		extern struct ifaddr *rp_m6b_ifa_ifwithaddr(
		    const struct sockaddr *addr);
		struct ifaddr *ifa = rp_m6b_ifa_ifwithaddr(addr);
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
#ifdef RP2350_M6B_NET
	{
		extern struct ifaddr *rp_m6b_ifa_ifwithnet(
		    const struct sockaddr *addr);
		struct ifaddr *ifa = rp_m6b_ifa_ifwithnet(addr);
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

int
ifa_add_loopback_route(struct ifaddr *ifa __unused, struct sockaddr *ia __unused)
{
	return (0);
}

int
ifa_del_loopback_route(struct ifaddr *ifa __unused, struct sockaddr *ia __unused)
{
	return (0);
}

int
ifa_switch_loopback_route(struct ifaddr *ifa __unused,
    struct sockaddr *ia __unused)
{
	return (0);
}

int
rt_addrmsg(int cmd __unused, struct ifaddr *ifa __unused, int fibnum __unused)
{
	return (0);
}

struct rib_head *
rt_table_init(int hsize __unused, int af __unused, u_int fibnum __unused)
{
	bzero(&rp_rib_head, sizeof(rp_rib_head));
	rp_rib_head.rib_family = af;
	rp_rib_head.rib_fibnum = fibnum;
	return (&rp_rib_head);
}

struct rib_head *
rt_tables_get_rnh(uint32_t table __unused, sa_family_t family __unused)
{
	return (&rp_rib_head);
}

struct rib_head *
rt_tables_get_rnh_safe(uint32_t table __unused, sa_family_t family __unused)
{
	return (&rp_rib_head);
}

u_int
rt_tables_get_gen(uint32_t table __unused, sa_family_t family __unused)
{
	return (1);
}

void
rib_foreach_table_walk_del(int family __unused, rib_filter_f_t *filter_f __unused,
    void *arg __unused)
{
}

int
rib_handle_ifaddr_info(uint32_t fibnum __unused, int cmd __unused,
    struct rt_addrinfo *info __unused)
{
	return (0);
}

int
rib_add_redirect(u_int fibnum __unused, struct sockaddr *dst __unused,
    struct sockaddr *gateway __unused, struct sockaddr *author __unused,
    struct ifnet *ifp __unused, int flags __unused, int expire_sec __unused)
{
	return (0);
}

struct nhop_object *
fib4_lookup(uint32_t fibnum __unused, struct in_addr dst, uint32_t scope __unused,
    uint32_t flags __unused, uint32_t flowid __unused)
{
	if ((ntohl(dst.s_addr) & 0xff000000u) == 0x7f000000u)
		return (&rp_lo_nhop);
#ifdef RP2350_M6B_NET
	{
		extern struct nhop_object *rp_m6b_fib4_lookup(
		    struct in_addr dst);
		return (rp_m6b_fib4_lookup(dst));
	}
#else
	return (NULL);
#endif
}

void
nhop_free(struct nhop_object *nh __unused)
{
}

int
nhop_get_rtflags(const struct nhop_object *nh __unused)
{
	return (0);
}

enum nhop_type
nhop_get_type(const struct nhop_object *nh __unused)
{
	return (0);
}

void
nhop_set_broadcast(struct nhop_object *nh __unused, bool b __unused)
{
}

void
nhop_set_pxtype_flag(struct nhop_object *nh __unused, int f __unused)
{
}

void
nhop_set_type(struct nhop_object *nh __unused, enum nhop_type t __unused)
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

void
arprequest(struct ifnet *ifp __unused, const struct in_addr *src __unused,
    const struct in_addr *dst __unused, u_char *lladdr __unused)
{
}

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

/* ---- M6a loopback bring-up ---- */
static void
rp_m6_net_init(void *arg __unused)
{
	struct sockaddr_in *sin = &rp_lo_ia.ia_addr;
	struct sockaddr_in *mask = &rp_lo_ia.ia_sockmask;

	extern void (*rp2350_net_poll)(void);
	extern void rp_m6_netisr_drain(void);

	rp_m6_cred_init();
	rp2350_net_poll = rp_m6_netisr_drain;
	thread0.td_ucred = &rp_m6_cred;
	thread0.td_realucred = &rp_m6_cred;
	proc0.p_ucred = &rp_m6_cred;

	bzero(&rp_loif, sizeof(rp_loif));
	bzero(&rp_lo_ia, sizeof(rp_lo_ia));
	bzero(&rp_lo_nhop, sizeof(rp_lo_nhop));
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
	rp_lo_nhop.nh_pksent = counter_u64_alloc(M_WAITOK);
	if (rp_lo_nhop.nh_pksent == NULL ||
	    rp_lo_ia.ia_ifa.ifa_ipackets == NULL ||
	    rp_lo_ia.ia_ifa.ifa_opackets == NULL ||
	    rp_lo_ia.ia_ifa.ifa_ibytes == NULL ||
	    rp_lo_ia.ia_ifa.ifa_obytes == NULL)
		panic("M6: counter allocation failed");
	CK_STAILQ_INSERT_TAIL(&loif->if_addrhead, &rp_lo_ia.ia_ifa, ifa_link);
	CK_STAILQ_INSERT_TAIL(&V_in_ifaddrhead, &rp_lo_ia, ia_link);
	CK_LIST_INSERT_HEAD(INADDR_HASH(rp_lo_ia.ia_addr.sin_addr.s_addr),
	    &rp_lo_ia, ia_hash);

	rp_lo_nhop.nh_ifp = loif;
	rp_lo_nhop.nh_aifp = loif;
	rp_lo_nhop.nh_ifa = &rp_lo_ia.ia_ifa;
	rp_lo_nhop.nh_mtu = 16384;
	rp_lo_nhop.nh_flags = 0;
	rp_lo_nhop.gw_sa.sa_family = AF_INET;
	rp_lo_nhop.gw_sa.sa_len = sizeof(struct sockaddr_in);

	printf("rp2350: M6 lo0 up (127.0.0.1/8, FreeBSD mbuf/netinet/socket)\n");
}
SYSINIT(rp2350_m6_net, SI_SUB_PROTO_DOMAIN, SI_ORDER_FIFTH,
    rp_m6_net_init, NULL);

static void
rp_m6_epoch_init(void *arg __unused)
{
	net_epoch_preempt = epoch_alloc("Net preemptible", EPOCH_PREEMPT);
}
SYSINIT(rp2350_m6_epoch, SI_SUB_EPOCH, SI_ORDER_ANY, rp_m6_epoch_init, NULL);

/* ---- M6a TCP and UDP loopback self-test ---- */
static const char rp_m6_tcp_msg[] = "FreeBSD mbuf/netinet loopback TCP ok";
static const char rp_m6_tcp_reply[] = "accepted over lo0";
static const char rp_m6_udp_msg[] = "FreeBSD mbuf/netinet loopback UDP ok";

static void
rp_m6_uio_init(struct uio *uio, struct iovec *iov, void *buf, size_t n,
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
rp_m6_send(struct socket *so, const char *buf, size_t len,
    struct sockaddr *addr, int flags)
{
	struct uio uio;
	struct iovec iov;

	rp_m6_uio_init(&uio, &iov, (void *)(uintptr_t)buf, len, UIO_WRITE);
	return (sosend(so, addr, &uio, NULL, NULL, flags, curthread));
}

static int
rp_m6_recv(struct socket *so, char *buf, size_t len, int flags)
{
	struct uio uio;
	struct iovec iov;

	rp_m6_uio_init(&uio, &iov, buf, len, UIO_READ);
	return (soreceive(so, NULL, &uio, NULL, NULL, &flags));
}

static int
rp_m6_tcp_test(void)
{
	struct sockaddr_in sin, peer;
	struct socket *lso = NULL, *cso = NULL, *aso = NULL;
	char rbuf[64];
	uint16_t cport;
	int error, i;

	printf("rp2350: M6 TCP loopback selftest starting\n");
	error = socreate(PF_INET, &lso, SOCK_STREAM, IPPROTO_TCP,
	    &rp_m6_cred, curthread);
	if (error != 0) {
		printf("rp2350: M6 TCP socreate(listen) failed: %d\n", error);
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
		printf("rp2350: M6 TCP bind/listen failed: %d\n", error);
		goto fail;
	}

	error = socreate(PF_INET, &cso, SOCK_STREAM, IPPROTO_TCP,
	    &rp_m6_cred, curthread);
	if (error != 0) {
		printf("rp2350: M6 TCP socreate(client) failed: %d\n", error);
		return (error);
	}
	error = soconnect(cso, (struct sockaddr *)&sin, curthread);
	if (error != 0) {
		printf("rp2350: M6 TCP connect failed: %d\n", error);
		goto fail;
	}
	rp_m6_netisr_drain();
	for (i = 0; i < 1000; i++) {
		rp_m6_netisr_drain();
		SOCK_LOCK(lso);
		if (!TAILQ_EMPTY(&lso->sol_comp)) {
			error = solisten_dequeue(lso, &aso, 0);
			break;
		}
		SOCK_UNLOCK(lso);
		DELAY(100);
	}
	if (aso == NULL) {
		printf("rp2350: M6 TCP accept queue empty\n");
		error = ETIMEDOUT;
		goto fail;
	}
	if (error != 0) {
		printf("rp2350: M6 TCP solisten_dequeue failed: %d\n", error);
		goto fail;
	}

	cport = sotoinpcb(cso)->inp_lport;
	error = rp_m6_send(cso, rp_m6_tcp_msg, sizeof(rp_m6_tcp_msg),
	    NULL, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: M6 TCP send failed: %d\n", error);
		goto fail;
	}
	rp_m6_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	error = rp_m6_recv(aso, rbuf, sizeof(rbuf), MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: M6 TCP server recv failed: %d\n", error);
		goto fail;
	}
	if (strcmp(rbuf, rp_m6_tcp_msg) != 0) {
		printf("rp2350: M6 TCP data mismatch: '%s'\n", rbuf);
		error = EIO;
		goto fail;
	}
	error = rp_m6_send(aso, rp_m6_tcp_reply, sizeof(rp_m6_tcp_reply),
	    NULL, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: M6 TCP reply send failed: %d\n", error);
		goto fail;
	}
	rp_m6_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	error = rp_m6_recv(cso, rbuf, sizeof(rbuf), MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: M6 TCP client recv failed: %d\n", error);
		goto fail;
	}
	if (strcmp(rbuf, rp_m6_tcp_reply) != 0) {
		printf("rp2350: M6 TCP reply mismatch: '%s'\n", rbuf);
		error = EIO;
		goto fail;
	}

	bzero(&peer, sizeof(peer));
	peer.sin_len = sizeof(peer);
	error = soaccept(aso, (struct sockaddr *)&peer);
	if (error != 0 || peer.sin_family != AF_INET ||
	    peer.sin_addr.s_addr != sin.sin_addr.s_addr ||
	    peer.sin_port != cport) {
		printf("rp2350: M6 TCP soaccept failed: %d family=%d port=%u\n",
		    error, peer.sin_family, ntohs(peer.sin_port));
		error = error != 0 ? error : EINVAL;
		goto fail;
	}
	printf("rp2350: M6 TCP loopback send/recv/accept OK (%u bytes)\n",
	    (unsigned)sizeof(rp_m6_tcp_msg));
	return (0);
fail:
	if (lso != NULL)
		soclose(lso);
	if (cso != NULL)
		soclose(cso);
	if (aso != NULL)
		soclose(aso);
	return (error);
}

static int
rp_m6_udp_test(void)
{
	struct sockaddr_in sin;
	struct socket *sso = NULL, *cso = NULL;
	char rbuf[64];
	int error;

	printf("rp2350: M6 UDP loopback selftest starting\n");
	error = socreate(PF_INET, &sso, SOCK_DGRAM, IPPROTO_UDP,
	    &rp_m6_cred, curthread);
	if (error != 0) {
		printf("rp2350: M6 UDP socreate(server) failed: %d\n", error);
		return (error);
	}
	bzero(&sin, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(12346);
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	error = sobind(sso, (struct sockaddr *)&sin, curthread);
	if (error != 0) {
		printf("rp2350: M6 UDP bind failed: %d\n", error);
		goto fail;
	}
	error = socreate(PF_INET, &cso, SOCK_DGRAM, IPPROTO_UDP,
	    &rp_m6_cred, curthread);
	if (error != 0) {
		printf("rp2350: M6 UDP socreate(client) failed: %d\n", error);
		return (error);
	}

	error = rp_m6_send(cso, rp_m6_udp_msg, sizeof(rp_m6_udp_msg),
	    (struct sockaddr *)&sin, MSG_DONTWAIT);
	if (error != 0) {
		printf("rp2350: M6 UDP send failed: %d\n", error);
		goto fail;
	}
	rp_m6_netisr_drain();
	bzero(rbuf, sizeof(rbuf));
	{
		struct uio uio;
		struct iovec iov;
		int flags = MSG_DONTWAIT;

		rp_m6_uio_init(&uio, &iov, rbuf, sizeof(rbuf), UIO_READ);
		error = soreceive(sso, NULL, &uio, NULL, NULL, &flags);
	}
	if (error != 0) {
		printf("rp2350: M6 UDP recv failed: %d\n", error);
		goto fail;
	}
	if (strcmp(rbuf, rp_m6_udp_msg) != 0) {
		printf("rp2350: M6 UDP data mismatch: '%s'\n", rbuf);
		error = EIO;
		goto fail;
	}
	printf("rp2350: M6 UDP loopback send/recv OK (%u bytes)\n",
	    (unsigned)sizeof(rp_m6_udp_msg));
	return (0);
fail:
	if (sso != NULL)
		soclose(sso);
	if (cso != NULL)
		soclose(cso);
	return (error);
}

static void
rp_m6_test_thread(void *arg __unused)
{
	int tcp_error, udp_error;

	/* Kernel threads do not inherit a credential from thread0. */
	curthread->td_ucred = &rp_m6_cred;
	curthread->td_realucred = &rp_m6_cred;

	DELAY(20000);
	tcp_error = rp_m6_tcp_test();
	udp_error = rp_m6_udp_test();
	if (tcp_error == 0 && udp_error == 0) {
		printf("rp2350: M6 FreeBSD mbuf/socket/netinet loopback "
		    "selftest OK\n");
	} else {
		printf("rp2350: M6 loopback selftest FAILED (tcp=%d udp=%d)\n",
		    tcp_error, udp_error);
	}
	for (;;)
		tsleep(&rp_m6_cred, PNOLOCK, "m6done", 0);
}

static void
rp_m6_start(void *dummy __unused)
{
	if (kthread_add(rp_m6_test_thread, NULL, NULL, NULL, 0, 0,
	    "m6net") != 0)
		panic("M6: kthread_add failed");
}
SYSINIT(rp2350_m6_start, SI_SUB_LAST, SI_ORDER_FIFTH, rp_m6_start, NULL);
