/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Minimal stubs for optional kernel subsystems referenced by
 * the imported FreeBSD mbuf/socket/netinet code but not needed for the
 * loopback data path (kqueue/select wakeups, AIO/sendfile, jail/khelp,
 * link-layer tables, taskqueues, sysctl handlers and wall-clock time).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/kernel.h>
#include <sys/khelp.h>
#include <sys/kthread.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/resourcevar.h>
#include <sys/selinfo.h>
#include <sys/sigio.h>
#include <sys/signalvar.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/sockopt.h>
#include <sys/sysctl.h>
#include <sys/taskqueue.h>
#include <sys/gtaskqueue.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <sys/caprights.h>
#include <sys/counter.h>
#include <sys/eventhandler.h>
#include <sys/vmmeter.h>
#include <vm/vm.h>
#include <vm/vm_page.h>

#include <net/if.h>
#include <net/if_var.h>
#include <net/if_llatbl.h>
#include <net/if_arp.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/in_pcb.h>
#include <netinet/tcp_var.h>
#include <netinet/udp_var.h>
#include <netinet/ip_carp.h>
#include <netinet/in_rss.h>
#include <net/bpf.h>
#include <net/if_vlan_var.h>
#include <sys/devctl.h>
#include <sys/uuid.h>
#include <sys/osd.h>

/* Kernel globals expected by the imported sources. */
long physmem = 128;
int tick;
struct taskqgroup *qgroup_softirq;
struct sysctl_oid sysctl___net;
struct sysctl_oid sysctl___net_link;
struct sysctl_oid sysctl___net_route;
MALLOC_DEFINE(M_RTABLE, "routetbl", "routing tables");
struct sysctl_oid sysctl___kern_features;
#ifndef RP2350_NET_ETHERNET
counter_u64_t arpstat[sizeof(struct arpstat) / sizeof(uint64_t)];
#endif
counter_u64_t tcp_bad_csums;
counter_u64_t tcp_comp_total;
counter_u64_t tcp_extra_mbuf;
counter_u64_t tcp_inp_lro_compressed;
counter_u64_t tcp_inp_lro_direct_queue;
counter_u64_t tcp_inp_lro_locks_taken;
counter_u64_t tcp_inp_lro_wokeup_queue;
counter_u64_t tcp_uncomp_total;
counter_u64_t tcp_would_have_but;

/* Optional link-layer hook pointers: none installed in this port. */
void (*vlan_input_p)(struct ifnet *, struct mbuf *);
int (*carp_forus_p)(struct ifnet *, u_char *);
int (*carp_output_p)(struct ifnet *, struct mbuf *, const struct sockaddr *);

const cap_rights_t cap_recv_rights = {{ 0 }};
const cap_rights_t cap_send_rights = {{ 0 }};

/* ---- time of day / uptime (RP2350 has only the 1 MHz uptime timer) ---- */
void
bintime(struct bintime *bt)
{
	binuptime(bt);
}

void
getbintime(struct bintime *bt)
{
	binuptime(bt);
}

void
getbinuptime(struct bintime *bt)
{
	binuptime(bt);
}

void
getboottimebin(struct bintime *bt)
{
	binuptime(bt);
}

void
microtime(struct timeval *tvp)
{
	struct bintime bt;

	binuptime(&bt);
	bintime2timeval(&bt, tvp);
}

void
getmicrotime(struct timeval *tvp)
{
	microtime(tvp);
}

void
getmicrouptime(struct timeval *tvp)
{
	microtime(tvp);
}

void
nanotime(struct timespec *tsp)
{
	struct bintime bt;

	binuptime(&bt);
	bintime2timespec(&bt, tsp);
}

void
nanouptime(struct timespec *tsp)
{
	nanotime(tsp);
}

void
_gone_in(int major __unused, const char *msg __unused, ...)
{
}

int
getenv_quad(const char *name __unused, quad_t *data __unused)
{
	return (0);
}

/* ---- deterministic PRNG for ISN/tcp offsets/arc4random users ---- */
static uint64_t rp_rand_state;

static uint64_t
rp_rand_next(void)
{
	uint64_t x = rp_rand_state;

	if (x == 0)
		x = 0x9e3779b97f4a7c15ULL;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	rp_rand_state = x;
	return (x);
}

void
arc4rand(void *ptr, u_int len, int reseed __unused)
{
	uint8_t *p = ptr;

	if (rp_rand_state == 0) {
		struct bintime bt;

		binuptime(&bt);
		rp_rand_state = ((uint64_t)bt.sec << 32) ^ bt.frac ^
		    0x9e3779b97f4a7c15ULL;
	}
	while (len > 0) {
		uint64_t v = rp_rand_next();

		while (len > 0 && v != 0) {
			*p++ = (uint8_t)v;
			v >>= 8;
			len--;
		}
	}
}

uint32_t
arc4random(void)
{
	return ((uint32_t)rp_rand_next());
}

void
arc4random_buf(void *ptr, size_t len)
{
	arc4rand(ptr, (u_int)len, 0);
}

uint32_t
arc4random_uniform(uint32_t upper_bound)
{
	if (upper_bound < 2)
		return (0);
	return (arc4random() % upper_bound);
}

/* ---- credentials / resource limits ---- */
int
chgsbsize(struct uidinfo *uip __unused, u_int *hiwat, u_int to,
    rlim_t max __unused)
{
	if (hiwat != NULL)
		*hiwat = to;
	return (1);
}

/* ---- select / kqueue wakeups (not used by the kernel loopback test) ---- */
void
seldrain(struct selinfo *sip __unused)
{
}

void
selrecord(struct thread *selector __unused, struct selinfo *sip __unused)
{
}

void
selwakeuppri(struct selinfo *sip __unused, int pri __unused)
{
}

void
knlist_init(struct knlist *knl __unused, void *lock __unused,
    void (*kl_lock)(void *) __unused, void (*kl_unlock)(void *) __unused,
    void (*kl_assert_lock)(void *, int) __unused)
{
}

void
knlist_init_mtx(struct knlist *knl __unused, struct mtx *lock __unused)
{
}

void
knlist_destroy(struct knlist *knl __unused)
{
}

int
knlist_empty(struct knlist *knl __unused)
{
	return (1);
}

void
knlist_add(struct knlist *knl __unused, struct knote *kn __unused,
    int islocked __unused)
{
}

void
knlist_remove(struct knlist *knl __unused, struct knote *kn __unused,
    int islocked __unused)
{
}

int
knote_triv_copy(struct knote *kn __unused, struct proc *p1 __unused)
{
	return (0);
}

/* ---- signals / file descriptor helpers ---- */
void
funsetown(struct sigio **sigiop)
{
	if (sigiop != NULL)
		*sigiop = NULL;
}

void
pgsigio(struct sigio **sigiop __unused, int sig __unused,
    int checkctty __unused)
{
}

int
_fdrop(struct file *fp __unused, struct thread *td __unused)
{
	return (0);
}

int
getsock(struct thread *td __unused, int fd __unused,
    const cap_rights_t *rightsp __unused, struct file **fpp __unused)
{
	return (EOPNOTSUPP);
}

int
getsock_cap(struct thread *td __unused, int fd __unused,
    const cap_rights_t *rightsp __unused, struct file **fpp __unused,
    struct filecaps *havecaps __unused)
{
	return (EOPNOTSUPP);
}

int
accept_filt_setopt(struct socket *so __unused, struct sockopt *sopt __unused)
{
	return (EINVAL);
}

/* ---- khelp / AIO / sendfile hooks ---- */
int
khelp_init_osd(uint32_t classes __unused, struct osd *hosd __unused)
{
	return (0);
}

int
khelp_destroy_osd(struct osd *hosd __unused)
{
	return (0);
}

int
soaio_queue_generic(struct socket *so __unused, struct kaiocb *job __unused)
{
	return (EOPNOTSUPP);
}

void
soaio_rcv(void *context __unused, int pending __unused)
{
}

void
soaio_snd(void *context __unused, int pending __unused)
{
}

void
sowakeup_aio(struct socket *so __unused, sb_which which __unused)
{
}

int
sendfile_wait_generic(struct socket *so __unused, off_t need __unused,
    int *space __unused)
{
	return (EOPNOTSUPP);
}

int
uiomove_fromphys(struct vm_page *ma[] __unused, vm_offset_t offset __unused,
    int n __unused, struct uio *uio __unused)
{
	return (EOPNOTSUPP);
}

void
bpfattach(struct ifnet *ifp __unused, u_int dlt __unused, u_int hdrlen __unused)
{
}

void
bpfdetach(struct ifnet *ifp __unused)
{
}

void
bpf_mtap(struct bpf_if *bp __unused, struct mbuf *m __unused)
{
}

void
bpf_mtap2(struct bpf_if *bp __unused, void *data __unused,
    u_int dlen __unused, struct mbuf *m __unused)
{
}

int
uuid_ether_add(const uint8_t *addr __unused)
{
	return (0);
}

int
uuid_ether_del(const uint8_t *addr __unused)
{
	return (0);
}

void
devctl_notify(const char *system __unused, const char *subsystem __unused,
    const char *type __unused, const char *data __unused)
{
}

void
rt_missmsg_fib(int type __unused, struct rt_addrinfo *info __unused,
    int flags __unused, int error __unused, int fibnum __unused)
{
}

int
rtsock_addrmsg(int cmd __unused, struct ifaddr *ifa __unused,
    int fibnum __unused)
{
	return (0);
}

int
rtsock_routemsg(int cmd __unused, struct rtentry *rt __unused,
    struct nhop_object *nh __unused, int fibnum __unused)
{
	return (0);
}

int
rtsock_routemsg_info(int cmd __unused, struct rt_addrinfo *info __unused,
    int fibnum __unused)
{
	return (0);
}

int
osd_register(u_int type __unused, osd_destructor_t destructor __unused,
    const osd_method_t *methods __unused)
{
	return (0);
}

void
eventhandler_prune_list(struct eventhandler_list *list __unused)
{
}

/* ---- sf_buf: identity-mapped direct map means the page itself is enough ---- */
struct sf_buf *
sf_buf_alloc(struct vm_page *m, int pri __unused)
{
	return ((struct sf_buf *)m);
}

void
sf_buf_free(struct sf_buf *sf __unused)
{
}

void
sf_buf_ref(struct sf_buf *sf __unused)
{
}

/* ---- taskqueues: creation is a no-op; network selftest runs synchronously ---- */
struct taskqueue *
taskqueue_create(const char *name __unused, int mflags __unused,
    taskqueue_enqueue_fn enqueue __unused, void *context __unused)
{
	return (NULL);
}

int
taskqueue_start_threads(struct taskqueue **tqp __unused, int count __unused,
    int pri __unused, const char *name __unused, ...)
{
	return (0);
}

void
taskqueue_thread_enqueue(void *context __unused)
{
}

int
taskqueue_enqueue_timeout_sbt(struct taskqueue *queue __unused,
    struct timeout_task *timeout_task __unused, sbintime_t sbt __unused,
    sbintime_t pr __unused, int flags __unused)
{
	return (0);
}

int
taskqueue_cancel_timeout(struct taskqueue *queue __unused,
    struct timeout_task *timeout_task __unused, u_int *pendp __unused)
{
	return (0);
}

void
taskqueue_drain_timeout(struct taskqueue *queue __unused,
    struct timeout_task *timeout_task __unused)
{
}

int
taskqgroup_attach_cpu(struct taskqgroup *qgroup __unused,
    struct grouptask *grptask __unused, void *uniq __unused, int cpu __unused,
    device_t dev __unused, struct resource *irq __unused,
    const char *name __unused)
{
	return (0);
}

/* ---- sysctl handler placeholders ---- */
int
sysctl_handle_bool(SYSCTL_HANDLER_ARGS)
{
	return (0);
}

int
sysctl_handle_counter_u64_array(SYSCTL_HANDLER_ARGS)
{
	return (0);
}

int
sysctl_msec_to_ticks(SYSCTL_HANDLER_ARGS)
{
	return (0);
}

int
sysctl_sec_to_timeval(SYSCTL_HANDLER_ARGS)
{
	return (0);
}

/* ---- counter(9) rate limiting (ICMP bad-port throttle) ---- */
struct counter_rate {
	int dummy;
};

struct counter_rate *
counter_rate_alloc(int flags __unused, int period __unused)
{
	return (malloc(sizeof(struct counter_rate), M_TEMP, M_WAITOK | M_ZERO));
}

void
counter_rate_free(struct counter_rate *cr)
{
	if (cr != NULL)
		free(cr, M_TEMP);
}

int64_t
counter_ratecheck(struct counter_rate *cr __unused, int64_t limit __unused)
{
	return (0);
}

uint64_t
counter_rate_get(struct counter_rate *cr __unused)
{
	return (0);
}

/* ---- module event dispatch: needed for DECLARE_CC_MODULE(newreno) ---- */
void
module_register_init(const void *arg)
{
	const moduledata_t *data = arg;

	if (data != NULL && data->evhand != NULL)
		(void)data->evhand(NULL, MOD_LOAD, data->priv);
}
