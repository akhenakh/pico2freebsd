/* SPDX-License-Identifier: BSD-2-Clause */
/* Identity-mapped RP2350 has no sf_buf KVA mappings to maintain. */
#ifndef _MACHINE_SF_BUF_H_
#define _MACHINE_SF_BUF_H_
#define SFBUF_MAP
#include <vm/vm_page.h>
static inline void sf_buf_map(struct sf_buf *sf __unused, int flags __unused) {}
static inline int sf_buf_unmap(struct sf_buf *sf __unused) { return (1); }
#endif
