/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Milestone M2 glue: no-MMU pmap and the small set of kernel services that
 * the real FreeBSD VM (vm_phys/vm_page), UMA and malloc need but which are
 * not yet imported (locking/sysctl/SMR/taskqueue).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/pcpu.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/sbuf.h>
#include <sys/smp.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/smr.h>
#include <sys/cpuset.h>
#include <sys/domainset.h>
#include <sys/time.h>
#include <sys/eventhandler.h>
#include <sys/taskqueue.h>
#include <sys/sleepqueue.h>
#include <sys/vmmeter.h>
#include <vm/vm.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pagequeue.h>
#include <vm/vm_pager.h>
#include <vm/vm_phys.h>
#include <vm/vm_param.h>
#include <vm/uma.h>
#include <vm/uma_int.h>

/* No-MMU identity mapping. */
vm_offset_t virtual_avail;
vm_offset_t virtual_end;
struct pmap kernel_pmap_store;
struct pcpu __pcpu[1];
struct pcpu *pcpup = &__pcpu[0];
u_int mp_maxid;
int mp_ncpus = 1;
int smp_active;
struct domainset domainset_firsttouch, domainset_interleave;
struct domainset domainset_fixed[MAXMEMDOM], domainset_prefer[MAXMEMDOM];
struct domainset domainset_roundrobin;
cpuset_t all_cpus;
struct sysctl_oid sysctl___vm, sysctl___vm_stats;
struct taskqueue *taskqueue_thread;
const struct pagerops *pagertab[16];
uma_zone_t pcpu_zone_4;
uma_zone_t pcpu_zone_8;
uma_zone_t pcpu_zone_16;
uma_zone_t pcpu_zone_32;
uma_zone_t pcpu_zone_64;
struct vmmeter vm_cnt;

vm_paddr_t
pmap_kextract(vm_offset_t va)
{
	return ((vm_paddr_t)va);
}

vm_offset_t
pmap_map(vm_offset_t *virt, vm_paddr_t start, vm_paddr_t end, int prot)
{
	(void)prot;
	*virt += end - start;
	return ((vm_offset_t)start);
}

void
pmap_page_init(vm_page_t m __unused)
{
}

void
pmap_page_set_memattr(vm_page_t m __unused, vm_memattr_t ma __unused)
{
}

void
pmap_zero_page(vm_page_t m)
{
	bzero((void *)VM_PAGE_TO_PHYS(m), PAGE_SIZE);
}

void
pmap_remove(pmap_t pmap __unused, vm_offset_t sva __unused, vm_offset_t eva __unused)
{
}

void
pmap_qenter(vm_offset_t va __unused, vm_page_t *m __unused, int count __unused)
{
}

void
pmap_qremove(vm_offset_t va __unused, int count __unused)
{
}

void
pmap_kenter(vm_offset_t va __unused, vm_size_t size __unused,
    vm_paddr_t pa __unused, int prot __unused)
{
}

void
pmap_kremove(vm_offset_t va __unused)
{
}

bool
pmap_page_is_mapped(vm_page_t m __unused)
{
	return (false);
}

bool
pmap_ps_enabled(pmap_t pmap __unused)
{
	return (false);
}

int
pmap_fault(pmap_t pmap __unused, vm_offset_t va __unused, uint32_t esr __unused,
    int mode __unused, bool maperr __unused)
{
	return (0);
}

void
pmap_init(void)
{
}

vm_offset_t
pmap_preboot_reserve_pages(u_int n __unused)
{
	return (0);
}

void
pmap_bootstrap(vm_offset_t va __unused)
{
}

/* Identity contiguous kernel memory used by UMA page_alloc/contig_alloc. */
static void *
rp2350_contig_pages(vm_size_t size, int flags, int domain)
{
	vm_size_t pages = howmany(size, PAGE_SIZE);
	vm_page_t m;

	if (pages == 0)
		return (NULL);
	m = vm_page_alloc_noobj_contig_domain(domain,
	    malloc2vm_flags(flags) | VM_ALLOC_WIRED, pages,
	    (vm_paddr_t)0, ~(vm_paddr_t)0, 1, 0, VM_MEMATTR_DEFAULT);
	if (m == NULL)
		return (NULL);
	return ((void *)VM_PAGE_TO_PHYS(m));
}

void *
kmem_malloc_domainset(struct domainset *ds __unused, vm_size_t size, int flags)
{
	return (rp2350_contig_pages(size, flags, 0));
}

void
kmem_free(void *addr, vm_size_t size)
{
	vm_paddr_t pa = (vm_paddr_t)(uintptr_t)addr;
	vm_page_t m;
	vm_size_t i;

	if (addr == NULL)
		return;
	m = PHYS_TO_VM_PAGE(pa);
	for (i = 0; i < size; i += PAGE_SIZE, m++) {
		vm_page_unwire_noq(m);
		vm_page_free(m);
	}
}

void *
kmem_alloc_contig_domainset(struct domainset *ds __unused, vm_size_t size,
    int flags, vm_paddr_t low __unused, vm_paddr_t high __unused,
    unsigned long alignment __unused, vm_memattr_t attr __unused)
{
	return (rp2350_contig_pages(size, flags, 0));
}

void *
kmem_alloc_contig(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high,
    unsigned long alignment, vm_memattr_t attr)
{
	return (kmem_alloc_contig_domainset(NULL, size, flags, low, high,
	    alignment, attr));
}

void
kmem_free_contig(void *addr, vm_size_t size)
{
	kmem_free(addr, size);
}

/* Minimal single-CPU counter(9) and pcpu zone setup. */
static void
rp2350_pcpu_zones_init(void *dummy __unused)
{
	pcpu_zone_4 = uma_zcreate("pcpu-4", 4, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_8 = uma_zcreate("pcpu-8", 8, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_16 = uma_zcreate("pcpu-16", 16, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_32 = uma_zcreate("pcpu-32", 32, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_64 = uma_zcreate("pcpu-64", 64, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
}
SYSINIT(rp2350_pcpu_zones, SI_SUB_COUNTER, SI_ORDER_FIRST,
    rp2350_pcpu_zones_init, NULL);

counter_u64_t
counter_u64_alloc(int flags)
{
	return (uma_zalloc_pcpu(pcpu_zone_8, flags | M_ZERO));
}

void
counter_u64_free(counter_u64_t c)
{
	uma_zfree_pcpu(pcpu_zone_8, c);
}

uint64_t
counter_u64_fetch(counter_u64_t c)
{
	return (atomic_load_64(c));
}

void
counter_u64_zero(counter_u64_t c)
{
	atomic_store_64(c, 0);
}

void counter_u64_sysinit(void *c __unused) {}
void counter_u64_sysuninit(void *c __unused) {}

void
domainset_init(void)
{
	int i;

	CPU_ZERO(&all_cpus);
	CPU_SET(0, &all_cpus);
	vm_ndomains = 1;
	DOMAINSET_ZERO(&all_domains);
	DOMAINSET_SET(0, &all_domains);
	DOMAINSET_COPY(&all_domains, &vm_min_domains);
	DOMAINSET_COPY(&all_domains, &vm_severe_domains);
	for (i = 0; i < 1; i++) {
		domainset_firsttouch.ds_mask = all_domains;
		domainset_firsttouch.ds_policy = DOMAINSET_POLICY_FIRSTTOUCH;
		domainset_firsttouch.ds_prefer = -1;
		domainset_firsttouch.ds_cnt = 1;
		domainset_firsttouch.ds_order[0] = 0;
		domainset_interleave = domainset_firsttouch;
		domainset_interleave.ds_policy = DOMAINSET_POLICY_INTERLEAVE;
		domainset_roundrobin = domainset_firsttouch;
		domainset_roundrobin.ds_policy = DOMAINSET_POLICY_ROUNDROBIN;
		domainset_fixed[i] = domainset_roundrobin;
		domainset_prefer[i] = domainset_roundrobin;
		domainset_prefer[i].ds_policy = DOMAINSET_POLICY_PREFER;
		domainset_prefer[i].ds_prefer = i;
	}
}

void
domainset_zero(void)
{
	if (rp2350_curthread != NULL)
		rp2350_curthread->td_domain.dr_policy = &domainset_roundrobin;
}

/* Preload/env/tunable helpers: no loader environment on RP2350. */
void *preload_search_by_type(const char *type __unused) { return (NULL); }
char *preload_fetch_addr(void *mod __unused) { return (NULL); }
size_t preload_fetch_size(void *mod __unused) { return (0); }
char *kern_getenv(const char *name __unused) { return (NULL); }
/* Built-in tunables sized for the RP2350's small SRAM budget. */
static const struct {
	const char *name;
	int value;
} rp2350_tunables[] = {
	{ "kern.ipc.maxsockets", 32 },
	{ "net.inet.ip.reass_hashsize", 16 },
	{ "net.inet.tcp.tcbhashsize", 32 },
	{ "net.inet.tcp.syncache.hashsize", 16 },
	{ "net.inet.tcp.syncache.bucketlimit", 2 },
	{ "net.inet.tcp.syncache.cachelimit", 32 },
	{ "net.inet.tcp.hostcache.hashsize", 16 },
	{ "net.inet.tcp.hostcache.bucketlimit", 2 },
	{ "net.inet.tcp.hostcache.cachelimit", 32 },
};
int
getenv_int(const char *name, int *data)
{
	size_t i;

	for (i = 0; i < nitems(rp2350_tunables); i++) {
		if (strcmp(name, rp2350_tunables[i].name) == 0) {
			if (data != NULL)
				*data = rp2350_tunables[i].value;
			return (1);
		}
	}
	return (0);
}
void freeenv(char *env __unused) {}
long long strtoq(const char *nptr __unused, char **endptr __unused, int base __unused) { return (0); }
int sysctl_remove_oid(struct sysctl_oid *oidp __unused, int del, int recurse __unused) { return (0); }
smr_t
smr_create(const char *name __unused, int limit __unused, int flags __unused)
{
	return (malloc(sizeof(struct smr), M_TEMP, M_WAITOK | M_ZERO));
}

vm_offset_t kva_alloc(vm_size_t size __unused) { return (0); }
void kva_free(vm_offset_t va __unused, vm_size_t size __unused) {}
int ratecheck(struct timeval *last __unused, const struct timeval *min __unused) { return (0); }
eventhandler_tag eventhandler_register(struct eventhandler_list *list __unused,
    const char *name __unused, void *func __unused, void *arg __unused,
    int priority __unused) { return (NULL); }
void eventhandler_deregister(struct eventhandler_list *list __unused,
    eventhandler_tag tag __unused) {}
struct eventhandler_list *eventhandler_find_list(const char *name __unused) { return (NULL); }
struct eventhandler_list *eventhandler_create_list(const char *name __unused) { return (NULL); }
void _timeout_task_init(struct taskqueue *queue __unused,
    struct timeout_task *tt __unused, int priority __unused,
    task_fn_t func __unused, void *context __unused) {}
int taskqueue_enqueue(struct taskqueue *queue __unused, struct task *task __unused) { return (0); }
int taskqueue_enqueue_timeout(struct taskqueue *queue __unused,
    struct timeout_task *tt __unused, int ticks __unused) { return (0); }
struct sysctl_oid *sysctl_add_oid(struct sysctl_ctx_list *clist __unused,
    struct sysctl_oid_list *parent __unused, int nbr __unused,
    const char *name __unused, int kind __unused, void *arg1 __unused,
    intmax_t arg2 __unused, int (*handler)(SYSCTL_HANDLER_ARGS) __unused,
    const char *fmt __unused, const char *descr __unused,
    const char *label __unused) { return (NULL); }
int sysctl_handle_16(SYSCTL_HANDLER_ARGS) { return (0); }
int sysctl_handle_32(SYSCTL_HANDLER_ARGS) { return (0); }
int sysctl_handle_64(SYSCTL_HANDLER_ARGS) { return (0); }
int sysctl_handle_counter_u64(SYSCTL_HANDLER_ARGS) { return (0); }

void
pagedaemon_wakeup(int domain __unused)
{
}

void
smr_init(void)
{
}

smr_seq_t
smr_advance(smr_t smr __unused)
{
	return (0);
}

bool
smr_poll(smr_t smr __unused, smr_seq_t goal __unused, bool wait __unused)
{
	return (true);
}

int sysctl_handle_long(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return (0); }
int sysctl_wire_old_buffer(struct sysctl_req *req __unused, size_t len __unused) { return (0); }
struct sbuf *
sbuf_new_for_sysctl(struct sbuf *s, char *buf __unused, int length,
    struct sysctl_req *req __unused)
{ sbuf_new(s, buf, length, SBUF_FIXEDLEN); return (s); }

/* Real VM bootstrap: call the imported FreeBSD VM/UMA init path. */
extern void vm_phys_early_startup(void);
extern vm_offset_t vm_page_startup(vm_offset_t);
extern void uma_startup1(vm_offset_t);
extern void domainset_init(void);
extern void domainset_zero(void);
extern void vm_set_page_size(void);
extern void explicit_bzero(void *, size_t);
extern struct vm_phys_seg vm_phys_segs[];
extern int vm_phys_nsegs;

void
explicit_bzero(void *d, size_t n)
{
	bzero(d, n);
}

static void
rp2350_vm_init(void *dummy __unused)
{
	extern char __bss_end[];
	vm_paddr_t start;
	u_int stack = 0x4000;

	/* Free all SRAM above the kernel image and the 16 KiB stack. */
	start = round_page((vm_paddr_t)(uintptr_t)__bss_end);
	phys_avail[0] = start;
	phys_avail[1] = 0x20078000; /* reserve 0x20078000+ for flat userland */
	(void)stack;
	phys_avail[2] = 0;
	phys_avail[3] = 0;

	domainset_init();
	vm_set_page_size();
	virtual_avail = vm_page_startup((vm_offset_t)start);
	domainset_zero();
	uma_startup1(virtual_avail);
	virtual_end = 0x2007f000;

	printf("rp2350: FreeBSD VM: %u pages; UMA ready\n", vm_cnt.v_page_count);
}
SYSINIT(rp2350_vm, SI_SUB_VM, SI_ORDER_FIRST, rp2350_vm_init, NULL);

void
tunable_int_init(const void *arg __unused)
{
}


uint32_t
rp_vm_total_pages(void)
{
	return ((uint32_t)vm_cnt.v_page_count);
}

uint32_t
rp_vm_free_pages(void)
{
	return ((uint32_t)vm_dom[0].vmd_free_count);
}

static void
rp2350_m2_selftest(void *dummy __unused)
{
	u_char *a, *b;
	int i;

	a = malloc(256, M_TEMP, M_WAITOK | M_ZERO);
	b = malloc(64, M_TEMP, M_WAITOK);
	if (a == NULL || b == NULL)
		panic("M2: malloc failed");
	for (i = 0; i < 256; i++) {
		if (a[i] != 0)
			panic("M2: M_ZERO not honoured at %d", i);
		a[i] = (u_char)(i ^ 0x5a);
	}
	for (i = 0; i < 64; i++)
		b[i] = (u_char)i;
	for (i = 0; i < 256; i++) {
		if (a[i] != (u_char)(i ^ 0x5a))
			panic("M2: malloc buffer corrupted at %d", i);
	}
	free(a, M_TEMP);
	free(b, M_TEMP);
	printf("rp2350: FreeBSD UMA malloc/free selftest OK\n");
}
SYSINIT(rp2350_m2_selftest, SI_SUB_VM_CONF, SI_ORDER_ANY,
    rp2350_m2_selftest, NULL);
