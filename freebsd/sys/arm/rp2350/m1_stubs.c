/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Milestone M1 stubs: enough FreeBSD kernel primitives to let real
 * sys/kern/init_main.c + subr_prf.c + subr_sbuf.c + subr_msgbuf.c run their
 * SYSINITs on the RP2350. Later milestones replace these with real sys/kern
 * and sys/vm implementations.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/cons.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kassert.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/msgbuf.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/sbuf.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/tty.h>
#include <sys/uio.h>
#include <sys/boottrace.h>

/* Kernel globals referenced by the imported FreeBSD sources. */
struct mtx Giant;
struct mtx msgbuf_lock;
struct sx proctree_lock;
struct msgbuf consmsgbuf;
struct tty *constty;
int cn_mute;
int log_open;
int kdb_active;
const char *panicstr;
struct proc *pageproc;
volatile time_t time_uptime;
struct sysctl_oid sysctl___kern;
struct sysctl_oid sysctl___debug;
bool boottrace_enabled;
int copyin(const void *uaddr, void *kaddr, size_t len)
{
	memcpy(kaddr, uaddr, len);
	return (0);
}

int copyinstr(const void *uaddr, void *kaddr, size_t len, size_t *done)
{
	size_t i = 0;
	const char *s = uaddr;
	char *d = kaddr;
	while (i < len) {
		d[i] = s[i];
		if (s[i] == '\0') {
			if (done != NULL)
				*done = i + 1;
			return (0);
		}
		i++;
	}
	return (ENAMETOOLONG);
}

int uiomove(void *cp, int n, struct uio *uio)
{
	(void)cp; (void)n; (void)uio;
	return (0);
}

struct uio *cloneuio(struct uio *uiop) { (void)uiop; return (NULL); }
void freeuio(struct uio *uio) { (void)uio; }

int getenv_string(const char *name, char *data, int size)
{
	(void)name; (void)data; (void)size;
	return (-1);
}

void sess_hold(struct session *s) { (void)s; }
void sess_release(struct session *s) { (void)s; }

int tty_checkoutq(struct tty *tp) { (void)tp; return (0); }
int tty_putchar(struct tty *tp, char c) { (void)tp; (void)c; return (0); }

/* Mutex/sx stubs: single-core M1 has no blocking locks yet. */
void _mtx_init(volatile uintptr_t *c, const char *name, const char *type,
    int opts) { (void)c; (void)name; (void)type; (void)opts; }
int _sleep(const void *chan, struct lock_object *lock, int pri,
    const char *wmesg, sbintime_t sbt, sbintime_t pr, int flags)
{ (void)chan; (void)lock; (void)pri; (void)wmesg; (void)sbt; (void)pr; (void)flags; return (0); }
int boottrace(const char *tdname, const char *eventfmt, ...)
{ (void)tdname; (void)eventfmt; return (0); }

int sysctl_handle_int(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return (0); }
int sysctl_handle_string(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return (0); }
int sysctl_handle_opaque(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return (0); }

/* Compiler ARM EABI memory helpers (clang may emit these calls). */
void __aeabi_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst; const uint8_t *s = src;
	while (n-- > 0)
		*d++ = *s++;
}
void __aeabi_memcpy4(void *d, const void *s, size_t n) { __aeabi_memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { __aeabi_memcpy(d, s, n); }
void __aeabi_memclr(void *dst, size_t n)
{
	uint8_t *d = dst;
	while (n-- > 0)
		*d++ = 0;
}
void __aeabi_memclr4(void *d, size_t n) { __aeabi_memclr(d, n); }
void __aeabi_memclr8(void *d, size_t n) { __aeabi_memclr(d, n); }
void __aeabi_memmove(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst; const uint8_t *s = src;
	if (d < s) {
		while (n-- > 0) *d++ = *s++;
	} else {
		d += n; s += n;
		while (n-- > 0) *--d = *--s;
	}
}
void __aeabi_memmove4(void *d, const void *s, size_t n) { __aeabi_memmove(d, s, n); }
void __aeabi_memmove8(void *d, const void *s, size_t n) { __aeabi_memmove(d, s, n); }
