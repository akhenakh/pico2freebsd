/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RP2350 no-MMU VM parameters: SRAM is identity mapped.
 */
#ifndef _MACHINE_VMPARAM_H_
#define _MACHINE_VMPARAM_H_

#define	MAXTSIZ		(16UL*1024*1024)
#define	DFLDSIZ		(16UL*1024*1024)
#define	MAXDSIZ		(16UL*1024*1024)
#define	DFLSSIZ		(256UL*1024)
#define	MAXSSIZ		(1UL*1024*1024)
#define	SGROWSIZ	(64UL*1024)

/* Identity-mapped physical/virtual space. */
#define	KERNBASE		0x00000000
#define	KERNVIRTADDR		0x20000000
#define	VM_MIN_ADDRESS		0x00001000
#define	VM_MAXUSER_ADDRESS	0x10000000
#define	VM_MAX_ADDRESS		VM_MAXUSER_ADDRESS
#define	SHAREDPAGE		(VM_MAXUSER_ADDRESS - PAGE_SIZE)
#define	USRSTACK		SHAREDPAGE
#define	VM_MIN_KERNEL_ADDRESS	0x20000000
#define	VM_MAX_KERNEL_ADDRESS	0x20080000

#define	VM_PHYSSEG_MAX		2
#define	VM_PHYSSEG_SPARSE
#define	VM_NFREEPOOL		1
#define	VM_FREEPOOL_DEFAULT	0
#define	VM_FREEPOOL_DIRECT	0
#define	VM_NFREELIST		1
#define	VM_FREELIST_DEFAULT	0
#define	VM_NFREEORDER		9
#define	VM_NRESERVLEVEL		0

#define	VM_KMEM_SIZE_SCALE	1
#define	VM_KMEM_SIZE_MIN	(64 * 1024)
#define	VM_KMEM_SIZE_MAX	(1024 * 1024)
#define	ZERO_REGION_SIZE	(16 * 1024)
#define	VM_MAX_AUTOTUNE_MAXUSERS	16
#define	VM_INITIAL_PAGEIN	16

/* Use the identity physical map as UMA's direct map. */
#define	UMA_USE_DMAP
#define	PMAP_HAS_DMAP		1
#define	PHYS_TO_DMAP(x)		((vm_offset_t)(x))
#define	DMAP_TO_PHYS(x)		((vm_paddr_t)(x))

#define	SFBUF
#define	SFBUF_MAP
#define	PMAP_HAS_LARGEPAGES	0
#define	MINIDUMP_PAGE_TRACKING	0
#define	MINIDUMP_STARTUP_PAGE_TRACKING 0

#endif
