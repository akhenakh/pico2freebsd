/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 (Cortex-M33) machine/scheduler glue for the FreeBSD kernel:
 * timebase, per-cpu/DPCPU bootstrap, context switch, cooperative idle
 * polling of callouts, and the kthread creation API.  The locking,
 * sleepqueue, turnstile, callout and ULE scheduler code lives in the
 * imported FreeBSD sources.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/stdarg.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/cpuset.h>
#include <sys/domainset.h>
#include <sys/eventhandler.h>
#include <sys/kdb.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/pcpu.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/conf.h>
#include <sys/resourcevar.h>
#include <sys/sched.h>
#include <sys/signalvar.h>
#include <sys/smp.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/turnstile.h>
#include <sys/unistd.h>
#include <sys/vmmeter.h>
#include <vm/vm.h>
#include <vm/vm_page.h>

DPCPU_DEFINE(sbintime_t, hardclocktime);
u_int hc_source_mask;
struct mtx devmtx;
uintptr_t dpcpu_off[MAXCPU];
struct pcpu *cpuid_to_pcpu[1];

void
random_harvest_queue_(const void *entropy __unused, u_int size __unused,
    enum random_entropy_source origin __unused)
{
}

static u_long rp_random_state = 0x12345678;
u_long
random(void)
{
	rp_random_state = rp_random_state * 1103515245 + 12345;
	return ((rp_random_state >> 1) & 0x7fffffff);
}

/* ---- timebase: RP2350 TIMER0 runs at 1 MHz ---- */
#define	RP2350_TIMER0	((volatile uint32_t *)0x400b0000)

static inline uint64_t
rp2350_usec(void)
{
	uint32_t lo, hi, hi2;

	do {
		lo = RP2350_TIMER0[0x0c / 4];	/* TIMELR latches high */
		hi = RP2350_TIMER0[0x08 / 4];	/* TIMEHR */
		hi2 = RP2350_TIMER0[0x08 / 4];
	} while (hi != hi2);
	return (((uint64_t)hi << 32) | lo);
}

volatile int ticks;
int stathz;
int hz = 100;
int maxproc = 16;
int maxfiles = 32;
int cold = 1;
int tc_precexp;
sbintime_t tick_sbt = SBT_1S / 100;
sbintime_t sbt_tickthreshold = SBT_1S * 1000;
volatile int rtc_generation = 1;
bool scheduler_stopped;
static uint64_t rp_last_tick_us;
static uint64_t rp_next_callout;

void
DELAY(int usec)
{
	uint64_t end = rp2350_usec() + (uint64_t)usec;

	while (rp2350_usec() < end)
		;
}

void
binuptime(struct bintime *bt)
{
	uint64_t us = rp2350_usec();

	bt->sec = us / 1000000;
	{
		uint64_t frac32 = (((uint64_t)(us % 1000000)) << 32) /
		    1000000;
		bt->frac = frac32 << 32;
	}
}

uint64_t
rp2350_cpu_ticks(void)
{
	return (rp2350_usec());
}

cpu_tick_f *cpu_ticks = rp2350_cpu_ticks;

void
cpu_new_callout(int cpu __unused, sbintime_t bt __unused, sbintime_t opt __unused)
{
}

int
cpu_idle_wakeup(int cpu __unused)
{
	return (1);
}

void (*rp2350_net_poll)(void);

/* Hardware timer: SysTick at hz (100 Hz) increments these from the
 * exception handler; PendSV is pended as a deferred reschedule hook.  Work
 * is still consumed at cooperative scheduler/callout polling points. */
volatile uint32_t rp2350_systick_ticks;
volatile uint32_t rp2350_pendsv_count;
volatile uint32_t rp2350_statclock_ticks;
volatile uint32_t rp2350_hardclock_ticks;
volatile uint32_t rp2350_softclock_runs;
volatile uint32_t rp2350_preempts;
volatile uint32_t rp2350_preempt_pending;
static uint32_t rp_last_systick_ticks;
static int rp2350_systick_enabled;

void
rp2350_systick_isr(void)
{
	rp2350_systick_ticks++;
	/* Pend PendSV for the deferred reschedule hook. */
	*(volatile uint32_t *)0xe000ed04 = (1u << 28);
}

void
rp2350_pendsv_preempt(uint32_t *saved, uint32_t *psp_hw)
{
	uint32_t *hw;

	rp2350_pendsv_count++;
	/* Only preempt Thread mode running on PSP (unprivileged userland).
	 * Handler-mode and kernel Thread-mode contexts are left alone. */
	if (curthread == NULL || curthread->td_proc == NULL ||
	    curthread->td_proc == &proc0 || curthread->td_proc->p_pid == 0)
		return;
	if ((saved[8] & 4u) == 0)
		return;
	hw = psp_hw;
	if (hw == NULL || hw[6] < 0x20078000u || hw[6] >= 0x2007a000u)
		return;
	rp2350_preempts++;
	kern_yield(PRI_USER);
}

static void
rp2350_systick_init(void)
{
	volatile uint32_t *csr = (volatile uint32_t *)0xe000e010;
	volatile uint32_t *rvr = (volatile uint32_t *)0xe000e014;
	volatile uint32_t *cvr = (volatile uint32_t *)0xe000e018;

	*csr = 0;
	/* RP2350 clk_sys is 150 MHz by default; 100 Hz tick. */
	*rvr = (150000000u / (uint32_t)hz) - 1u;
	*cvr = 0;
	*csr = 7;	/* ENABLE | TICKINT | CLKSOURCE */
	rp2350_systick_enabled = 1;
}

static void
rp2350_poll_time(void)
{
	extern void rp_console_poll(void);
	rp_console_poll();
	if (rp2350_systick_enabled) {
		uint32_t st = rp2350_systick_ticks;
		int n = (int)(st - rp_last_systick_ticks);

		if (n > 0) {
			rp_last_systick_ticks = st;
			ticks += n;
			rp2350_hardclock_ticks += (uint32_t)n;
			rp2350_statclock_ticks += (uint32_t)n;
			if (curthread != NULL && curthread->td_proc != NULL)
				sched_clock(curthread, n);
		}
	} else {
		uint64_t us = rp2350_usec();

		if (us - rp_last_tick_us >= (uint64_t)(1000000 / hz)) {
			int n = (int)((us - rp_last_tick_us) /
			    (1000000 / hz));
			rp_last_tick_us += (uint64_t)n * (1000000 / hz);
			ticks += n;
			if (curthread != NULL && curthread->td_proc != NULL)
				sched_clock(curthread, n);
		}
	}
	if (curthread != NULL && !TD_IS_IDLETHREAD(curthread)) {
		if (rp2350_systick_enabled && rp2350_hardclock_ticks != 0)
			rp2350_softclock_runs++;
	}
	callout_process(sbinuptime());
}

/* Syscall-boundary preemption point: advance the hardware clock and let ULE
 * choose another runnable thread when a tick elapsed since the last poll. */
void
rp2350_preempt_point(void)
{
	uint32_t before = rp2350_hardclock_ticks;

	rp2350_poll_time();
	/* Syscall boundary is a safe point to account pending ticks.  A direct
	 * yield here would switch from SVC Handler mode into saved Thread-mode
	 * kernel stacks; keep the actual switch to cooperative safe points. */
	if (curthread != NULL && !TD_IS_IDLETHREAD(curthread) &&
	    rp2350_hardclock_ticks != before && sched_runnable() > 0)
		rp2350_preempt_pending = 1;
}

/* Offsets chosen by the compiler for the two entries in set_pcpu that
 * the imported callout code needs.  Copy the link-time image into RAM. */
static uint8_t rp_dpcpu_area[4096] __attribute__((aligned(16)));

static void
rp2350_pcpu_bootstrap(void)
{
	uintptr_t start = DPCPU_START;
	uintptr_t bytes = DPCPU_BYTES;

	if (bytes > sizeof(rp_dpcpu_area))
		panic("DPCPU area too large: %lu", (u_long)bytes);
	bzero(rp_dpcpu_area, sizeof(rp_dpcpu_area));
	bcopy((const void *)start, rp_dpcpu_area, bytes);
	pcpup->pc_dynamic = (uintptr_t)rp_dpcpu_area - start;
	dpcpu_off[0] = pcpup->pc_dynamic;
	pcpup->pc_cpuid = 0;
	pcpup->pc_domain = 0;
	pcpup->pc_zpcpu_offset = 0;
	pcpup->pc_curthread = &thread0;
	pcpup->pc_rm_queue.rmq_next = &pcpup->pc_rm_queue;
	pcpup->pc_rm_queue.rmq_prev = &pcpup->pc_rm_queue;
}

/* ---- CPU hooks required by the imported scheduler/locks ---- */
struct rp_pcb {
	uint32_t *sp;
	uint32_t psp;
};
extern void rp_mpu_switch_thread(struct thread *td);
static inline uint32_t
rp_get_psp(void)
{
	uint32_t v;
	__asm __volatile("mrs %0, psp" : "=r" (v));
	return (v);
}
static inline void
rp_set_psp(uint32_t v)
{
	__asm __volatile("msr psp, %0" : : "r" (v) : "memory");
}

static struct cpuset rp_cpuset0;

static void rp2350_kthread_entry(void) __attribute__((noreturn));
static void rp2350_switch(uint32_t **oldsp, uint32_t *newsp);
static void rp2350_throw(uint32_t *newsp) __dead2;

struct rp_kthread {
	struct thread td;
	uint64_t td_sched[10];
	struct rp_pcb pcb;
	uint8_t stack[4096];
	uint8_t pad[64];
	int used;
	void (*func)(void *);
	void *arg;
} __attribute__((aligned(32)));

#ifdef RP2350_NET_ETHERNET
#define	RP_KTHREAD_MAX	10
#else
#define	RP_KTHREAD_MAX	9
#endif
static struct rp_kthread rp_kthreads[RP_KTHREAD_MAX] __attribute__((aligned(32)));
#define	RP_KPROC_MAX	6
static struct proc rp_procs[RP_KPROC_MAX] __attribute__((aligned(16)));
static struct pstats rp_pstats[RP_KPROC_MAX];
static int rp_next_proc = 1;
static int rp_next_tid = THREAD0_TID + 1;
static struct rp_pcb rp_pcb0;

static struct rp_kthread *
rp_kthread_of(struct thread *td)
{
	int i;

	for (i = 0; i < RP_KTHREAD_MAX; i++)
		if (&rp_kthreads[i].td == td)
			return (&rp_kthreads[i]);
	return (NULL);
}

/*
 * Prepare a stopped child thread to resume inside userland at a copied stack:
 * copy the parent's active stack (from the SVC entry user SP to the stack top)
 * into the child stack, build a synthetic kernel switch context below it and
 * return the child's translated user SP.
 */
int
rp_kthread_fork_prepare(struct thread *child, struct thread *parent,
    uintptr_t parent_user_sp, void *resume_data, uintptr_t *child_user_sp)
{
	extern void rp2350_fork_resume(void);
	struct rp_kthread *ckt, *pkt;
	uintptr_t ctop, ptop, cusp, used;
	uint32_t *sp;
	int i;

	ckt = rp_kthread_of(child);
	pkt = rp_kthread_of(parent);
	if (ckt == NULL || pkt == NULL)
		return (-1);
	ctop = (uintptr_t)ckt->stack + sizeof(ckt->stack);
	ptop = (uintptr_t)pkt->stack + sizeof(pkt->stack);
	if (parent_user_sp < (uintptr_t)pkt->stack || parent_user_sp > ptop)
		return (-1);
	used = ptop - parent_user_sp;
	if (used + 64 > sizeof(ckt->stack))
		return (-1);
	cusp = ctop - used;
	memcpy((void *)cusp, (const void *)parent_user_sp, used);
	sp = (uint32_t *)(cusp - 36);
	for (i = 0; i < 8; i++)
		sp[i] = 0;
	/* r4 = resume frame pointer (filled in by caller). */
	sp[0] = (uint32_t)(uintptr_t)resume_data;
	sp[8] = ((uint32_t)(uintptr_t)rp2350_fork_resume) | 1u;
	ckt->pcb.sp = sp;
	ckt->func = NULL;
	child->td_critnest = 0;
	child->td_md.md_spinlock_count = 0;
	child->td_md.md_saved_cspr = 0;
	child->td_oncpu = 0;
	child->td_lastcpu = 0;
	*child_user_sp = cusp;
	return (0);
}

/* Prepare a forked unprivileged child: its user stack was already copied by
 * vfs.c into the child's PSP stack region; only the kernel switch context
 * is needed here. */
int
rp_kthread_fork_prepare_psp(struct thread *child, void *resume_data)
{
	extern void rp2350_fork_resume_psp(void);
	struct rp_kthread *ckt;
	uint32_t *sp;
	int i;

	ckt = rp_kthread_of(child);
	if (ckt == NULL)
		return (-1);
	sp = (uint32_t *)(ckt->stack + sizeof(ckt->stack)) - 9;
	for (i = 0; i < 8; i++)
		sp[i] = 0;
	sp[0] = (uint32_t)(uintptr_t)resume_data;
	sp[8] = ((uint32_t)(uintptr_t)rp2350_fork_resume_psp) | 1u;
	ckt->pcb.sp = sp;
	ckt->func = NULL;
	child->td_critnest = 0;
	child->td_md.md_spinlock_count = 0;
	child->td_md.md_saved_cspr = 0;
	child->td_oncpu = 0;
	child->td_lastcpu = 0;
	return (0);
}

void
rp_kthread_schedule(struct thread *td)
{
	thread_lock(td);
	sched_add(td, SRQ_BORING);
	thread_unlock(td);
}

void
cpu_thread_alloc(struct thread *td __unused)
{
}

void
cpu_thread_free(struct thread *td __unused)
{
}

void
cpu_thread_clean(struct thread *td __unused)
{
}

void
cpu_thread_exit(struct thread *td __unused)
{
}

void
cpu_switch(struct thread *old, struct thread *new, struct mtx *mtx)
{
	struct rp_pcb *op = (struct rp_pcb *)old->td_pcb;
	struct rp_pcb *np = (struct rp_pcb *)new->td_pcb;

	old->td_lock = mtx;
	op->psp = rp_get_psp();
	rp_set_psp(np->psp);
	rp_mpu_switch_thread(new);
	rp2350_curthread = new;
	pcpup->pc_curthread = new;
	rp2350_switch(&op->sp, np->sp);
	rp2350_curthread = old;
	pcpup->pc_curthread = old;
}

void
cpu_throw(struct thread *old __unused, struct thread *new)
{
	struct rp_pcb *np = (struct rp_pcb *)new->td_pcb;

	rp_set_psp(np->psp);
	rp_mpu_switch_thread(new);
	rp2350_curthread = new;
	pcpup->pc_curthread = new;
	rp2350_throw(np->sp);
}

void
cpu_idle(int busy __unused)
{
	/*
	 * Cooperative uniprocessor idle: keep polling the 1 MHz timer so
	 * callouts/timeouts still fire while every thread is asleep.
	 */
	for (;;) {
		rp2350_poll_time();
		if (sched_runnable() > 0)
			return;
		if (rp2350_net_poll != NULL)
			rp2350_net_poll();
		DELAY(100);
	}
}

void
spinlock_enter(void)
{
	struct thread *td = curthread;
	uint32_t primask;

	if (td == NULL)
		return;
	if (td->td_md.md_spinlock_count == 0) {
		__asm __volatile("mrs %0, primask\n\tcpsid i" : "=r" (primask));
		td->td_md.md_saved_cspr = primask;
	}
	td->td_md.md_spinlock_count++;
}

void
spinlock_exit(void)
{
	struct thread *td = curthread;

	if (td == NULL)
		return;
	td->td_md.md_spinlock_count--;
	if (td->td_md.md_spinlock_count == 0) {
		uint32_t primask = (uint32_t)td->td_md.md_saved_cspr;
		__asm __volatile("msr primask, %0" : : "r" (primask) : "memory");
	}
}

/* ---- minimal process/cpuset/signal/kdb support ---- */
char *
cpusetobj_strprint(char *buf, const cpuset_t *set)
{
	int i;
	char *p = buf;

	for (i = 0; i < CPU_SETSIZE; i++) {
		if (CPU_ISSET(i, set)) {
			if (p != buf)
				*p++ = ',';
			*p++ = (char)('0' + i);
		}
	}
	*p = '\0';
	return (buf);
}

struct cpuset *
cpuset_ref(struct cpuset *cs)
{
	if (cs != NULL)
		cs->cs_ref++;
	return (cs);
}

void
cpuset_rel(struct cpuset *cs __unused)
{
}

int
cpuset_setithread(lwpid_t id __unused, int cpu __unused)
{
	return (0);
}

typedef struct cpuset *cpuset_t_p;

static struct cpu_group rp_cpu_group;

struct cpu_group *
smp_topo(void)
{
	bzero(&rp_cpu_group, sizeof(rp_cpu_group));
	CPU_ZERO(&rp_cpu_group.cg_mask);
	CPU_SET(0, &rp_cpu_group.cg_mask);
	rp_cpu_group.cg_count = 1;
	rp_cpu_group.cg_first = 0;
	rp_cpu_group.cg_last = 0;
	rp_cpu_group.cg_level = 1;
	return (&rp_cpu_group);
}

struct cpu_group *
smp_topo_find(struct cpu_group *top, int cpu)
{
	if (top != NULL && CPU_ISSET(cpu, &top->cg_mask))
		return (top);
	return (NULL);
}

struct pcpu *
pcpu_find(u_int cpuid)
{
	return (cpuid == 0 ? pcpup : NULL);
}

void
ast_register(int ast __unused, int ast_flags __unused, int tdp __unused,
    void (*f)(struct thread *, int) __unused)
{
}

void
ast_sched_locked(struct thread *td __unused, int tda __unused)
{
}

void
ast_unsched_locked(struct thread *td __unused, int tda __unused)
{
}

int
sig_ast_checksusp(struct thread *td __unused)
{
	return (0);
}

int
sig_ast_needsigchk(struct thread *td __unused)
{
	return (0);
}

void
kdb_backtrace(void)
{
}

void
kdb_backtrace_thread(struct thread *td __unused)
{
}

void
kdb_reenter(void)
{
}

int
eventratecheck(struct timeval *last __unused, int *cur __unused, int max __unused)
{
	return (0);
}

void
thread_stash(struct thread *td __unused)
{
}

struct lock_class lock_class_lockmgr;

/* ---- kthread creation ---- */
static int
rp_kthread_setup(void (*func)(void *), void *arg, struct proc *p,
    struct thread **newtdp, int flags, const char *name)
{
	struct rp_kthread *kt = NULL;
	struct thread *td, *oldtd;
	int i;

	for (i = 0; i < RP_KTHREAD_MAX; i++) {
		if (!rp_kthreads[i].used) {
			kt = &rp_kthreads[i];
			break;
		}
	}
	if (kt == NULL)
		return (ENOMEM);
	if (p == NULL)
		p = &proc0;
	bzero(kt, sizeof(*kt));
	kt->used = 1;
	kt->func = func;
	kt->arg = arg;
	td = &kt->td;
	td->td_proc = p;
	td->td_tid = rp_next_tid++;
	strlcpy(td->td_name, name, sizeof(td->td_name));
	td->td_flags = TDF_INMEM;
	td->td_pflags = TDP_KTHREAD;
	td->td_pri_class = PRI_TIMESHARE;
	td->td_user_pri = PUSER;
	td->td_base_user_pri = PUSER;
	td->td_lend_user_pri = PRI_MAX;
	td->td_priority = PVM;
	td->td_base_pri = PVM;
	td->td_state = TDS_INACTIVE;
	td->td_critnest = 1;
	td->td_domain.dr_policy = &domainset_roundrobin;
	td->td_cpuset = cpuset_ref(&rp_cpuset0);
	td->td_sleepqueue = sleepq_alloc();
	td->td_turnstile = turnstile_alloc();
	LIST_INIT(&td->td_contested);
	callout_init(&td->td_slpcallout, 1);
	td->td_kstack = (vm_offset_t)kt->stack;
	td->td_kstack_pages = sizeof(kt->stack) / PAGE_SIZE;
	td->td_pcb = (struct pcb *)&kt->pcb;
	/* Initial kernel context: rp2350_switch pops r4-r11 then pc. */
	{
		uint32_t *sp = (uint32_t *)(kt->stack + sizeof(kt->stack)) - 9;
		for (i = 0; i < 8; i++)
			sp[i] = 0;
		sp[8] = ((uint32_t)(uintptr_t)rp2350_kthread_entry) | 1;
		kt->pcb.sp = sp;
	}
	TAILQ_INSERT_TAIL(&p->p_threads, td, td_plist);
	p->p_numthreads++;
	if (newtdp != NULL)
		*newtdp = td;

	oldtd = curthread;
	thread_lock(oldtd);
	sched_fork_thread(oldtd, td);
	TD_SET_CAN_RUN(td);
	thread_unlock(oldtd);
	if ((flags & RFSTOPPED) == 0) {
		thread_lock(td);
		sched_add(td, SRQ_BORING);
	}
	return (0);
}

int
kthread_add(void (*func)(void *), void *arg, struct proc *p,
    struct thread **newtdp, int flags, int pages __unused, const char *fmt, ...)
{
	char name[MAXCOMLEN + 1];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(name, sizeof(name), fmt, ap);
	va_end(ap);
	return (rp_kthread_setup(func, arg, p, newtdp, flags, name));
}

int
kproc_kthread_add(void (*func)(void *), void *arg, struct proc **procptr,
    struct thread **tdptr, int flags, int pages __unused, const char *procname,
    const char *fmt, ...)
{
	struct proc *p;
	struct thread *td;
	char name[MAXCOMLEN + 1];
	va_list ap;

	if (*procptr != NULL) {
		va_start(ap, fmt);
		vsnprintf(name, sizeof(name), fmt, ap);
		va_end(ap);
		return (rp_kthread_setup(func, arg, *procptr, tdptr, flags, name));
	}
	if (rp_next_proc >= (int)howmany(sizeof(rp_procs), sizeof(rp_procs[0])))
		return (ENOMEM);
	p = &rp_procs[rp_next_proc];
	bzero(p, sizeof(*p));
	bzero(&rp_pstats[rp_next_proc], sizeof(rp_pstats[0]));
	p->p_pid = rp_next_proc;
	p->p_magic = P_MAGIC;
	p->p_state = PRS_NORMAL;
	p->p_flag = P_SYSTEM | P_INMEM | P_KPROC;
	p->p_stats = &rp_pstats[rp_next_proc];
	TAILQ_INIT(&p->p_threads);
	mtx_init(&p->p_mtx, "process lock", NULL, MTX_DEF | MTX_DUPOK);
	mtx_init(&p->p_slock, "process slock", NULL, MTX_SPIN);
	rp_next_proc++;
	va_start(ap, fmt);
	vsnprintf(name, sizeof(name), fmt, ap);
	va_end(ap);
	*procptr = p;
	return (rp_kthread_setup(func, arg, p, tdptr, flags, name));
}

static void
rp2350_kthread_entry(void)
{
	struct thread *td = curthread;
	struct rp_kthread *kt = rp_kthread_of(td);

	td->td_critnest = 0;
	td->td_md.md_spinlock_count = 0;
	td->td_md.md_saved_cspr = 0;
	__asm __volatile("cpsie i" : : : "memory");
	td->td_oncpu = 0;
	td->td_lastcpu = 0;
	td->td_lock = (kt != NULL && kt->func != NULL) ? td->td_lock : td->td_lock;
	if (kt == NULL)
		panic("kthread entry: unknown thread");
	kt->func(kt->arg);
	for (;;)
		tsleep(&kt->used, PNOLOCK, "done", 0);
}

/* ---- early bootstrap before mi_startup ---- */
extern char __vector_table[];

void
rp2350_sched_early_init(void)
{
	struct thread *td = &thread0;
	struct proc *p = &proc0;

	/* We may be entered from a Pico SDK core-0 stage: take over the
	 * vector table and make sure no Pico alarm/SysTick/NVIC interrupt is
	 * left armed. */
	*(volatile uint32_t *)0xe000e010 = 0;	/* SysTick CTRL */
	for (int i = 0; i < 8; i++) {
		*(volatile uint32_t *)(0xe000e180 + 4 * i) = 0xffffffffu;
		*(volatile uint32_t *)(0xe000e280 + 4 * i) = 0xffffffffu;
	}
	*(volatile uint32_t *)0xe000ed08 = (uint32_t)(uintptr_t)__vector_table;
	{
		extern void rp_usb_cdc_enable_irq(void);
		rp_usb_cdc_enable_irq();
	}
	/* Let SysTick preempt SVC Handler mode (e.g. while idle is reached from
	 * a parked syscall); SVC/PendSV use lower configurable priority. */
	*(volatile uint32_t *)0xe000ed1c =
	    (*(volatile uint32_t *)0xe000ed1c & 0x00ffffffu) | (0x80u << 24);
	*(volatile uint32_t *)0xe000ed20 =
	    (*(volatile uint32_t *)0xe000ed20 & 0x0000ffffu) |
	    (0x80u << 16) | (0x00u << 24);
	__asm __volatile("dsb\n\tisb" : : : "memory");
	pcpup = &__pcpu[0];
	cpuid_to_pcpu[0] = pcpup;
	bzero(pcpup, sizeof(*pcpup));
	rp2350_pcpu_bootstrap();

	bzero(&rp_cpuset0, sizeof(rp_cpuset0));
	rp_cpuset0.cs_ref = 1;
	CPU_ZERO(&rp_cpuset0.cs_mask);
	CPU_SET(0, &rp_cpuset0.cs_mask);
	rp_cpuset0.cs_domain = &domainset_roundrobin;

	bzero(p, sizeof(*p));
	p->p_pid = 0;
	p->p_magic = P_MAGIC;
	p->p_state = PRS_NORMAL;
	p->p_flag = P_SYSTEM | P_INMEM | P_KPROC;
	p->p_numthreads = 1;
	TAILQ_INIT(&p->p_threads);
	td->td_proc = p;
	td->td_tid = THREAD0_TID;
	strcpy(td->td_name, "thread0");
	td->td_state = TDS_RUNNING;
	td->td_pri_class = PRI_TIMESHARE;
	td->td_user_pri = PUSER;
	td->td_base_user_pri = PUSER;
	td->td_lend_user_pri = PRI_MAX;
	td->td_priority = PVM;
	td->td_base_pri = PVM;
	td->td_oncpu = 0;
	td->td_lastcpu = 0;
	td->td_flags = TDF_INMEM;
	td->td_pflags = TDP_KTHREAD;
	td->td_critnest = 0;
	td->td_domain.dr_policy = &domainset_roundrobin;
	td->td_cpuset = &rp_cpuset0;
	td->td_pcb = (struct pcb *)&rp_pcb0;
	TAILQ_INSERT_TAIL(&p->p_threads, td, td_plist);
	rp2350_curthread = td;
	pcpup->pc_curthread = td;

	/* Set up basic mutex/Giant before any SYSINIT runs. */
	mutex_init();
	sched_instance_select();
	sched_init();
	rp_last_tick_us = rp2350_usec();
	rp2350_systick_init();
	printf("rp2350: ULE scheduler and locks initialized\n");
}

/* ---- Scheduler self-test threads and completion probe ---- */
static volatile int rp_sched_stage;
static int rp_sched_shared;
static int rp_sched_done;
static struct mtx rp_sched_mtx;
static struct sx rp_sched_sx;

static void
rp_sched_worker(void *arg)
{
	int id = (int)(intptr_t)arg;
	int err;

	if (id == 0) {
		sx_xlock(&rp_sched_sx);
		printf("rp2350: kthread 0 holds sx, sleeping for timeout\n");
		err = tsleep(&rp_sched_stage, PPAUSE, "schedslp", 3);
		printf("rp2350: kthread 0 woke from timeout (err=%d)\n", err);
		mtx_lock(&rp_sched_mtx);
		rp_sched_shared++;
		mtx_unlock(&rp_sched_mtx);
		sx_xunlock(&rp_sched_sx);
		rp_sched_done++;
	} else {
		printf("rp2350: kthread 1 contending on sx\n");
		sx_xlock(&rp_sched_sx);
		printf("rp2350: kthread 1 acquired sx after contention\n");
		sx_xunlock(&rp_sched_sx);
		rp_sched_done++;
	}
	if (rp_sched_done == 2) {
		printf("rp2350: locking/sleepqueue/callout self-test passed\n");
		printf("rp2350: SysTick/PendSV ticks=%u pendsv=%u preempts=%u\n",
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_pendsv_count,
		    (unsigned)rp2350_preempts);
	}
	for (;;)
		tsleep(&rp_sched_done, PNOLOCK, "worker", 0);
}


int
rp_sched_list_threads(char *buf, size_t cap)
{
	size_t used = 0;
	int i;

	if (cap == 0)
		return (0);
	buf[0] = '\0';
	for (i = 0; i < RP_KTHREAD_MAX; i++) {
		struct thread *td = &rp_kthreads[i].td;
		int n;
		if (!rp_kthreads[i].used)
			continue;
		n = snprintf(buf + used, cap - used,
		    "%2d %-10s state=%d pri=%d wmesg=%s\n", i,
		    td->td_name, TD_GET_STATE(td), td->td_priority,
		    td->td_wmesg ? td->td_wmesg : "-");
		if (n < 0 || (size_t)n >= cap - used)
			break;
		used += (size_t)n;
	}
	return ((int)used);
}

static void
rp_sched_start(void *dummy __unused)
{
	mtx_init(&rp_sched_mtx, "schedtest", NULL, MTX_DEF);
	sx_init(&rp_sched_sx, "schedsx");
	if (kthread_add(rp_sched_worker, (void *)(intptr_t)0, NULL, NULL, 0, 0,
	    "schedw0") != 0 ||
	    kthread_add(rp_sched_worker, (void *)(intptr_t)1, NULL, NULL, 0, 0,
	    "schedw1") != 0)
		panic("scheduler: kthread_add failed");
	printf("rp2350: spawned 2 FreeBSD kthreads\n");
}
SYSINIT(rp2350_sched_start, SI_SUB_LAST, SI_ORDER_SECOND, rp_sched_start, NULL);
