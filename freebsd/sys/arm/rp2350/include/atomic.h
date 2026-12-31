/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Cortex-M33 (ARMv8-M) atomic operations for FreeBSD.
 * 32-bit and smaller operations use LDREX/STREX through clang's C11
 * atomics; 64-bit operations run with interrupts masked, which is
 * sufficient for the single-core kernel (core 1 runs the network stack
 * and does not share these words).
 */
#ifndef _MACHINE_ATOMIC_H_
#define _MACHINE_ATOMIC_H_

#include <sys/atomic_common.h>

#define isb()  __asm __volatile("isb" : : : "memory")
#define dsb()  __asm __volatile("dsb" : : : "memory")
#define dmb()  __asm __volatile("dmb" : : : "memory")
#define mb()   dmb()
#define wmb()  dmb()
#define rmb()  dmb()

static __inline uint32_t
rp2350_irq_disable(void)
{
	uint32_t old;
	__asm __volatile("mrs %0, primask\n\tcpsid i" : "=r" (old) : : "memory");
	return (old);
}

static __inline void
rp2350_irq_restore(uint32_t old)
{
	__asm __volatile("msr primask, %0" : : "r" (old) : "memory");
}

#define ATOMIC_IRQ_LOCK()	uint32_t __rp_irq = rp2350_irq_disable()
#define ATOMIC_IRQ_UNLOCK()	rp2350_irq_restore(__rp_irq)

/* 32-bit */
static __inline void
atomic_add_32(volatile uint32_t *p, uint32_t v)
{
	__atomic_fetch_add(p, v, __ATOMIC_RELAXED);
}
static __inline void
atomic_subtract_32(volatile uint32_t *p, uint32_t v)
{
	__atomic_fetch_sub(p, v, __ATOMIC_RELAXED);
}
static __inline void
atomic_set_32(volatile uint32_t *p, uint32_t v)
{
	__atomic_fetch_or(p, v, __ATOMIC_RELAXED);
}
static __inline void
atomic_clear_32(volatile uint32_t *p, uint32_t v)
{
	__atomic_fetch_and(p, ~v, __ATOMIC_RELAXED);
}
static __inline uint32_t
atomic_fetchadd_32(volatile uint32_t *p, uint32_t v)
{
	return (__atomic_fetch_add(p, v, __ATOMIC_RELAXED));
}
static __inline uint32_t
atomic_readandclear_32(volatile uint32_t *p)
{
	return (__atomic_exchange_n(p, 0, __ATOMIC_RELAXED));
}
static __inline uint32_t
atomic_swap_32(volatile uint32_t *p, uint32_t v)
{
	return (__atomic_exchange_n(p, v, __ATOMIC_RELAXED));
}
static __inline int
atomic_cmpset_32(volatile uint32_t *p, uint32_t old, uint32_t new)
{
	uint32_t exp = old;
	return (__atomic_compare_exchange_n(p, &exp, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static __inline int
atomic_fcmpset_32(volatile uint32_t *p, uint32_t *old, uint32_t new)
{
	return (__atomic_compare_exchange_n(p, old, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static __inline uint32_t
atomic_load_acq_32(volatile uint32_t *p)
{
	return (__atomic_load_n(p, __ATOMIC_ACQUIRE));
}
static __inline void
atomic_store_rel_32(volatile uint32_t *p, uint32_t v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}
static __inline int
atomic_testandset_32(volatile uint32_t *p, uint32_t bit)
{
	uint32_t old = __atomic_fetch_or(p, 1u << bit, __ATOMIC_RELAXED);
	return ((old >> bit) & 1);
}
static __inline int
atomic_testandclear_32(volatile uint32_t *p, uint32_t bit)
{
	uint32_t old = __atomic_fetch_and(p, ~(1u << bit), __ATOMIC_RELAXED);
	return ((old >> bit) & 1);
}

/* 16-bit */
static __inline void
atomic_add_16(volatile uint16_t *p, uint16_t v) { __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_subtract_16(volatile uint16_t *p, uint16_t v) { __atomic_fetch_sub(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_set_16(volatile uint16_t *p, uint16_t v) { __atomic_fetch_or(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_clear_16(volatile uint16_t *p, uint16_t v) { __atomic_fetch_and(p, (uint16_t)~v, __ATOMIC_RELAXED); }
static __inline int
atomic_cmpset_16(volatile uint16_t *p, uint16_t old, uint16_t new)
{
	uint16_t exp = old;
	return (__atomic_compare_exchange_n(p, &exp, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static __inline int
atomic_fcmpset_16(volatile uint16_t *p, uint16_t *old, uint16_t new)
{
	return (__atomic_compare_exchange_n(p, old, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}

/* 8-bit */
static __inline void
atomic_add_8(volatile uint8_t *p, uint8_t v) { __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_subtract_8(volatile uint8_t *p, uint8_t v) { __atomic_fetch_sub(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_set_8(volatile uint8_t *p, uint8_t v) { __atomic_fetch_or(p, v, __ATOMIC_RELAXED); }
static __inline void
atomic_clear_8(volatile uint8_t *p, uint8_t v) { __atomic_fetch_and(p, (uint8_t)~v, __ATOMIC_RELAXED); }
static __inline int
atomic_cmpset_8(volatile uint8_t *p, uint8_t old, uint8_t new)
{
	uint8_t exp = old;
	return (__atomic_compare_exchange_n(p, &exp, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}
static __inline int
atomic_fcmpset_8(volatile uint8_t *p, uint8_t *old, uint8_t new)
{
	return (__atomic_compare_exchange_n(p, old, new, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}

/* 64-bit: interrupts masked. */
#define ATOMIC64_DEF(NAME, OP)						\
static __inline uint64_t						\
atomic_##NAME##_64(volatile uint64_t *p, uint64_t v)			\
{									\
	ATOMIC_IRQ_LOCK();						\
	uint64_t old = *p;						\
	*p = (OP);							\
	ATOMIC_IRQ_UNLOCK();						\
	return (old);							\
}
static __inline void atomic_add_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p += v; ATOMIC_IRQ_UNLOCK(); }
static __inline void atomic_subtract_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p -= v; ATOMIC_IRQ_UNLOCK(); }
static __inline void atomic_set_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p |= v; ATOMIC_IRQ_UNLOCK(); }
static __inline void atomic_clear_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p &= ~v; ATOMIC_IRQ_UNLOCK(); }
static __inline uint64_t atomic_fetchadd_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); uint64_t old = *p; *p += v; ATOMIC_IRQ_UNLOCK(); return (old); }
static __inline uint64_t atomic_readandclear_64(volatile uint64_t *p)
{ ATOMIC_IRQ_LOCK(); uint64_t old = *p; *p = 0; ATOMIC_IRQ_UNLOCK(); return (old); }
static __inline uint64_t atomic_swap_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); uint64_t old = *p; *p = v; ATOMIC_IRQ_UNLOCK(); return (old); }
static __inline int atomic_cmpset_64(volatile uint64_t *p, uint64_t old, uint64_t new)
{
	int r = 0;
	ATOMIC_IRQ_LOCK();
	if (*p == old) { *p = new; r = 1; }
	ATOMIC_IRQ_UNLOCK();
	return (r);
}
static __inline int atomic_fcmpset_64(volatile uint64_t *p, uint64_t *old, uint64_t new)
{
	int r = 0;
	ATOMIC_IRQ_LOCK();
	if (*p == *old) { *p = new; r = 1; } else { *old = *p; }
	ATOMIC_IRQ_UNLOCK();
	return (r);
}
static __inline uint64_t atomic_load_64(volatile uint64_t *p)
{ ATOMIC_IRQ_LOCK(); uint64_t v = *p; ATOMIC_IRQ_UNLOCK(); return (v); }
static __inline void atomic_store_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p = v; ATOMIC_IRQ_UNLOCK(); }
static __inline uint64_t atomic_load_acq_64(volatile uint64_t *p)
{ ATOMIC_IRQ_LOCK(); uint64_t v = *p; ATOMIC_IRQ_UNLOCK(); return (v); }
static __inline void atomic_store_rel_64(volatile uint64_t *p, uint64_t v)
{ ATOMIC_IRQ_LOCK(); *p = v; ATOMIC_IRQ_UNLOCK(); }
static __inline int atomic_testandset_64(volatile uint64_t *p, uint64_t bit)
{
	int r;
	ATOMIC_IRQ_LOCK();
	r = (*p >> bit) & 1; *p |= (1ULL << bit);
	ATOMIC_IRQ_UNLOCK();
	return (r);
}
static __inline int atomic_testandclear_64(volatile uint64_t *p, uint64_t bit)
{
	int r;
	ATOMIC_IRQ_LOCK();
	r = (*p >> bit) & 1; *p &= ~(1ULL << bit);
	ATOMIC_IRQ_UNLOCK();
	return (r);
}

/* 32-bit aliases for long/int/ptr. */
#define atomic_add_long			atomic_add_32
#define atomic_add_int			atomic_add_32
#define atomic_add_ptr			atomic_add_32
#define atomic_subtract_long		atomic_subtract_32
#define atomic_subtract_int		atomic_subtract_32
#define atomic_subtract_ptr		atomic_subtract_32
#define atomic_set_long			atomic_set_32
#define atomic_set_int			atomic_set_32
#define atomic_set_ptr			atomic_set_32
#define atomic_set_short		atomic_set_16
#define atomic_clear_long		atomic_clear_32
#define atomic_clear_int		atomic_clear_32
#define atomic_clear_ptr		atomic_clear_32
#define atomic_clear_short		atomic_clear_16
#define atomic_fetchadd_long		atomic_fetchadd_32
#define atomic_fetchadd_int		atomic_fetchadd_32
#define atomic_fetchadd_ptr		atomic_fetchadd_32
#define atomic_readandclear_long	atomic_readandclear_32
#define atomic_readandclear_int		atomic_readandclear_32
#define atomic_readandclear_ptr		atomic_readandclear_32
#define atomic_swap_long		atomic_swap_32
#define atomic_swap_int			atomic_swap_32
#define atomic_swap_ptr			atomic_swap_32
#define atomic_cmpset_long		atomic_cmpset_32
#define atomic_cmpset_int		atomic_cmpset_32
#define atomic_cmpset_ptr		atomic_cmpset_32
#define atomic_fcmpset_long		atomic_fcmpset_32
#define atomic_fcmpset_int		atomic_fcmpset_32
#define atomic_fcmpset_ptr		atomic_fcmpset_32
#define atomic_load_acq_long		atomic_load_acq_32
#define atomic_load_acq_int		atomic_load_acq_32
#define atomic_load_acq_ptr		atomic_load_acq_32
#define atomic_store_rel_long		atomic_store_rel_32
#define atomic_store_rel_int		atomic_store_rel_32
#define atomic_store_rel_ptr		atomic_store_rel_32
#define atomic_testandset_long		atomic_testandset_32
#define atomic_testandset_int		atomic_testandset_32
#define atomic_testandset_ptr		atomic_testandset_32
#define atomic_testandclear_long	atomic_testandclear_32
#define atomic_testandclear_int		atomic_testandclear_32
#define atomic_testandclear_ptr		atomic_testandclear_32

#define ATOMIC_ACQ_REL(NAME, W)						\
static __inline void							\
atomic_##NAME##_acq_##W(__volatile uint##W##_t *p, uint##W##_t v)	\
{ atomic_##NAME##_##W(p, v); dmb(); }					\
static __inline void							\
atomic_##NAME##_rel_##W(__volatile uint##W##_t *p, uint##W##_t v)	\
{ dmb(); atomic_##NAME##_##W(p, v); }
ATOMIC_ACQ_REL(add, 16)
ATOMIC_ACQ_REL(add, 32)
ATOMIC_ACQ_REL(add, 64)
ATOMIC_ACQ_REL(subtract, 16)
ATOMIC_ACQ_REL(subtract, 32)
ATOMIC_ACQ_REL(subtract, 64)
ATOMIC_ACQ_REL(set, 16)
ATOMIC_ACQ_REL(set, 32)
ATOMIC_ACQ_REL(set, 64)
ATOMIC_ACQ_REL(clear, 16)
ATOMIC_ACQ_REL(clear, 32)
ATOMIC_ACQ_REL(clear, 64)

#define ATOMIC_ACQ_REL_LONG(NAME)					\
static __inline void atomic_##NAME##_acq_long(volatile u_long *p, u_long v) \
{ atomic_##NAME##_long(p, v); dmb(); }					\
static __inline void atomic_##NAME##_rel_long(volatile u_long *p, u_long v) \
{ dmb(); atomic_##NAME##_long(p, v); }
ATOMIC_ACQ_REL_LONG(add)
ATOMIC_ACQ_REL_LONG(subtract)
ATOMIC_ACQ_REL_LONG(set)
ATOMIC_ACQ_REL_LONG(clear)

#define ATOMIC_ACQ_REL_INT(NAME)					\
static __inline void atomic_##NAME##_acq_int(volatile u_int *p, u_int v) \
{ atomic_##NAME##_int(p, v); dmb(); }					\
static __inline void atomic_##NAME##_rel_int(volatile u_int *p, u_int v) \
{ dmb(); atomic_##NAME##_int(p, v); }
ATOMIC_ACQ_REL_INT(add)
ATOMIC_ACQ_REL_INT(subtract)
ATOMIC_ACQ_REL_INT(set)
ATOMIC_ACQ_REL_INT(clear)

static __inline int atomic_cmpset_acq_32(volatile uint32_t *p, uint32_t o, uint32_t n)
{ int r = atomic_cmpset_32(p, o, n); dmb(); return (r); }
static __inline int atomic_cmpset_rel_32(volatile uint32_t *p, uint32_t o, uint32_t n)
{ dmb(); return (atomic_cmpset_32(p, o, n)); }
static __inline int atomic_cmpset_acq_64(volatile uint64_t *p, uint64_t o, uint64_t n)
{ int r = atomic_cmpset_64(p, o, n); dmb(); return (r); }
static __inline int atomic_cmpset_rel_64(volatile uint64_t *p, uint64_t o, uint64_t n)
{ dmb(); return (atomic_cmpset_64(p, o, n)); }
static __inline int atomic_cmpset_acq_16(volatile uint16_t *p, uint16_t o, uint16_t n)
{ int r = atomic_cmpset_16(p, o, n); dmb(); return (r); }
static __inline int atomic_cmpset_rel_16(volatile uint16_t *p, uint16_t o, uint16_t n)
{ dmb(); return (atomic_cmpset_16(p, o, n)); }
static __inline int atomic_cmpset_acq_8(volatile uint8_t *p, uint8_t o, uint8_t n)
{ int r = atomic_cmpset_8(p, o, n); dmb(); return (r); }
static __inline int atomic_cmpset_rel_8(volatile uint8_t *p, uint8_t o, uint8_t n)
{ dmb(); return (atomic_cmpset_8(p, o, n)); }
static __inline int atomic_fcmpset_acq_32(volatile uint32_t *p, uint32_t *o, uint32_t n)
{ int r = atomic_fcmpset_32(p, o, n); dmb(); return (r); }
static __inline int atomic_fcmpset_rel_32(volatile uint32_t *p, uint32_t *o, uint32_t n)
{ dmb(); return (atomic_fcmpset_32(p, o, n)); }
static __inline int atomic_fcmpset_acq_64(volatile uint64_t *p, uint64_t *o, uint64_t n)
{ int r = atomic_fcmpset_64(p, o, n); dmb(); return (r); }
static __inline int atomic_fcmpset_rel_64(volatile uint64_t *p, uint64_t *o, uint64_t n)
{ dmb(); return (atomic_fcmpset_64(p, o, n)); }
static __inline int atomic_fcmpset_acq_16(volatile uint16_t *p, uint16_t *o, uint16_t n)
{ int r = atomic_fcmpset_16(p, o, n); dmb(); return (r); }
static __inline int atomic_fcmpset_rel_16(volatile uint16_t *p, uint16_t *o, uint16_t n)
{ dmb(); return (atomic_fcmpset_16(p, o, n)); }
static __inline int atomic_fcmpset_acq_8(volatile uint8_t *p, uint8_t *o, uint8_t n)
{ int r = atomic_fcmpset_8(p, o, n); dmb(); return (r); }
static __inline int atomic_fcmpset_rel_8(volatile uint8_t *p, uint8_t *o, uint8_t n)
{ dmb(); return (atomic_fcmpset_8(p, o, n)); }

#define atomic_cmpset_acq_long		atomic_cmpset_acq_32
#define atomic_cmpset_rel_long		atomic_cmpset_rel_32
#define atomic_cmpset_acq_int		atomic_cmpset_acq_32
#define atomic_cmpset_rel_int		atomic_cmpset_rel_32
#define atomic_cmpset_acq_ptr		atomic_cmpset_acq_32
#define atomic_cmpset_rel_ptr		atomic_cmpset_rel_32
#define atomic_fcmpset_acq_long		atomic_fcmpset_acq_32
#define atomic_fcmpset_rel_long		atomic_fcmpset_rel_32
#define atomic_fcmpset_acq_int		atomic_fcmpset_acq_32
#define atomic_fcmpset_rel_int		atomic_fcmpset_rel_32
#define atomic_fcmpset_acq_ptr		atomic_fcmpset_acq_32
#define atomic_fcmpset_rel_ptr		atomic_fcmpset_rel_32
#define atomic_add_acq_long		atomic_add_acq_32
#define atomic_add_rel_long		atomic_add_rel_32
#define atomic_add_acq_int		atomic_add_acq_32
#define atomic_add_rel_int		atomic_add_rel_32
#define atomic_add_acq_ptr		atomic_add_acq_32
#define atomic_add_rel_ptr		atomic_add_rel_32
#define atomic_subtract_acq_long	atomic_subtract_acq_32
#define atomic_subtract_rel_long	atomic_subtract_rel_32
#define atomic_subtract_acq_int		atomic_subtract_acq_32
#define atomic_subtract_rel_int		atomic_subtract_rel_32
#define atomic_subtract_acq_ptr		atomic_subtract_acq_32
#define atomic_subtract_rel_ptr		atomic_subtract_rel_32
#define atomic_set_acq_long		atomic_set_acq_32
#define atomic_set_rel_long		atomic_set_rel_32
#define atomic_set_acq_int		atomic_set_acq_32
#define atomic_set_rel_int		atomic_set_rel_32
#define atomic_set_acq_ptr		atomic_set_acq_32
#define atomic_set_rel_ptr		atomic_set_rel_32
#define atomic_clear_acq_long		atomic_clear_acq_32
#define atomic_clear_rel_long		atomic_clear_rel_32
#define atomic_clear_acq_int		atomic_clear_acq_32
#define atomic_clear_rel_int		atomic_clear_rel_32
#define atomic_clear_acq_ptr		atomic_clear_acq_32
#define atomic_clear_rel_ptr		atomic_clear_rel_32
#define atomic_testandset_acq_long	atomic_testandset_long
#define atomic_testandset_acq_int	atomic_testandset_int
#define atomic_testandset_acq_ptr	atomic_testandset_ptr

#define atomic_thread_fence_acq()	dmb()
#define atomic_thread_fence_rel()	dmb()
#define atomic_thread_fence_acq_rel()	dmb()
#define atomic_thread_fence_seq_cst()	dmb()

/* Some FreeBSD code checks this. */
#define	ARM_HAVE_ATOMIC64

#endif
