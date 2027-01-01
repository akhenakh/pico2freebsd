/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD vnode/VOP ramfs, a small FreeBSD-ABI syscall
 * layer, and execution of a flat Thumb userland image loaded in SRAM.
 *
 * The vnode operations use the genuine FreeBSD VFS types and the
 * generated vnode_if.h/VOP dispatch; the filesystem keeps inodes and
 * file data in a small static RAM arena (no page cache / buffers).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/stdarg.h>
#include <sys/bus.h>
#include <sys/dirent.h>
#include <sys/errno.h>
#include <sys/event.h>
#include <sys/fcntl.h>
#include <sys/file.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysent.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <sys/vnode.h>
#include <sys/ucred.h>

MALLOC_DEFINE(M_IOV, "iov", "iovslabs");
void vdrop(struct vnode *vp __unused) {}
void vop_create_pre(void *a __unused) {}
void vop_create_post(void *a __unused, int rc __unused) {}
void vop_mkdir_pre(void *a __unused) {}
void vop_mkdir_post(void *a __unused, int rc __unused) {}
void vop_remove_pre(void *a __unused) {}
void vop_remove_post(void *a __unused, int rc __unused) {}
void vop_rename_pre(void *a __unused) {}
void vop_rename_post(void *a __unused, int rc __unused) {}
void vop_setattr_pre(void *a __unused) {}
void vop_setattr_post(void *a __unused, int rc __unused) {}
void vop_open_post(void *a __unused, int rc __unused) {}
void vop_close_post(void *a __unused, int rc __unused) {}
void vop_read_post(void *a __unused, int rc __unused) {}
void knote(struct knlist *list __unused, long hint __unused, int lockflags __unused) {}
char *
strrchr(const char *s, int c)
{
	const char *last = NULL;

	for (;; s++) {
		if (*s == (char)c)
			last = s;
		if (*s == '\0')
			return ((char *)(uintptr_t)last);
	}
}

extern int rp_kthread_fork_prepare(struct thread *child, struct thread *parent,
    uintptr_t parent_user_sp, void *resume_data, uintptr_t *child_user_sp);
extern void rp_kthread_schedule(struct thread *td);
extern int rp_kthread_fork_prepare_psp(struct thread *child, void *resume_data);

extern char rp_user_blob_start[], rp_user_blob_end[];
extern char rp_hello_blob_start[], rp_hello_blob_end[];

#define	RP_USER_ADDR	0x20078000u
#define	RP_SIG_RESTORER_ADDR	(RP_USER_ADDR + 0x1f80u)
static const uint8_t rp_sig_restorer[] = {
	0x68, 0x46, 0x40, 0xf2, 0xa1, 0x17, 0x00, 0xdf, 0xfe, 0xe7
};
#define	RP_RAMFS_INODES	18
#define	RP_RAMFS_DATA	1024
#define	RP_MAXFD	16

enum rp_dev_kind {
	RPDEV_NONE = 0,
	RPDEV_NULL,
	RPDEV_ZERO,
	RPDEV_CONSOLE,
};

struct rp_inode {
	int used;
	int dev;
	__enum_uint8(vtype) type;
	char name[NAME_MAX + 1];
	struct rp_inode *parent;
	uint8_t data[RP_RAMFS_DATA];
	size_t size;
	struct vnode vn;
};

static struct rp_inode rp_inodes[RP_RAMFS_INODES];
static struct rp_inode *rp_root;
#define	RP_NCACHE	4
struct rp_ncache_ent {
	int valid;
	struct rp_inode *dir;
	struct rp_inode *ino;
	char name[NAME_MAX + 1];
};
static struct rp_ncache_ent rp_ncache[RP_NCACHE];
static void
rp_ncache_flush(void)
{
	bzero(rp_ncache, sizeof(rp_ncache));
}
static struct rp_inode *
rp_ncache_get(struct rp_inode *dir, const char *name)
{
	int i;
	for (i = 0; i < RP_NCACHE; i++) {
		if (rp_ncache[i].valid && rp_ncache[i].dir == dir &&
		    strcmp(rp_ncache[i].name, name) == 0)
			return (rp_ncache[i].ino);
	}
	return (NULL);
}
static void
rp_ncache_put(struct rp_inode *dir, const char *name, struct rp_inode *ino)
{
	int i, slot = 0;
	for (i = 0; i < RP_NCACHE; i++) {
		if (!rp_ncache[i].valid) { slot = i; break; }
		if (rp_ncache[i].dir == dir &&
		    strcmp(rp_ncache[i].name, name) == 0) { slot = i; break; }
	}
	rp_ncache[slot].valid = 1;
	rp_ncache[slot].dir = dir;
	rp_ncache[slot].ino = ino;
	strlcpy(rp_ncache[slot].name, name, sizeof(rp_ncache[slot].name));
}
static struct mount rp_mount;
static struct vop_vector rp_ramfs_vnodeops;
static int rp_user_done;
static int rp_user_exit_code;
static uintptr_t rp_exec_pending;
static int rp_exit_pending;
static void rp_vfs_user_exit_stub(void);
static struct proc *rp_user_proc;
static uint32_t *rp_svc_saved;
static uint32_t *rp_svc_hw;
#define	RP_EXEC_AREA_OFF	0x2000u
#define	RP_EXEC_AREA_SIZE	0x1000u
#define	RP_EXEC_MAXARG		8
#define	RP_EXEC_STR_MAX		512
static char rp_exec_strbuf[RP_EXEC_STR_MAX];
static uint16_t rp_exec_argoff[RP_EXEC_MAXARG];
static uint16_t rp_exec_envoff[RP_EXEC_MAXARG];
static int rp_exec_argc;
static int rp_exec_envc;
static uint32_t rp_exec_argv;
static uint32_t rp_exec_envp;

struct rp_file {
	struct vnode *vp;
	int flags;
	off_t offset;
	int used;
};

struct rp_fork_resume {
	uint32_t sp;
	uint32_t r0, r1, r2, r3, r12, lr, pc, apsr;
	uint32_t r4, r5, r6, r7, r8, r9, r10, r11;
};

enum rp_proc_state {
	RP_PS_RUNNING = 1,
	RP_PS_EXITED,
};

#define	RP_MAXPROC	4
#define	RP_USER_STACK_SIZE	2048
static uint8_t rp_user_stacks[RP_MAXPROC - 1][RP_USER_STACK_SIZE]
    __attribute__((aligned(RP_USER_STACK_SIZE)));
static uintptr_t rp_current_ustack;
static size_t rp_current_ustack_size;
#define	RP_COPY_BASE	0xE000ED94u
#define	MPU_CTRL	(*(volatile uint32_t *)(RP_COPY_BASE + 0x00))
#define	MPU_RNR		(*(volatile uint32_t *)(RP_COPY_BASE + 0x04))
#define	MPU_RBAR	(*(volatile uint32_t *)(RP_COPY_BASE + 0x08))
#define	MPU_RLAR	(*(volatile uint32_t *)(RP_COPY_BASE + 0x0c))
#define	MPU_MAIR0	(*(volatile uint32_t *)(RP_COPY_BASE + 0x2c))
static inline void rp_dsb_isb(void)
{
	__asm __volatile("dsb\n\tisb" : : : "memory");
}
static void
rp_mpu_disable(void)
{
	MPU_CTRL = 0;
	rp_dsb_isb();
}
static void
rp_mpu_region(int region, uintptr_t base, uint32_t size, uint32_t ap, int xn)
{
	uint32_t rbar = ((uint32_t)base & 0xffffffe0u) | ((ap & 3u) << 1) |
	    (xn ? 1u : 0u);
	uint32_t rlar = (((uint32_t)(base + size - 1u)) & 0xffffffe0u) | 1u;

	MPU_RNR = (uint32_t)region;
	__asm __volatile("dsb" : : : "memory");
	MPU_RBAR = rbar;
	MPU_RLAR = rlar;
	__asm __volatile("dsb" : : : "memory");
}
static void
rp_mpu_enable(void)
{
	int i;

	rp_mpu_disable();
	MPU_MAIR0 = 0x000000ffu;	/* attr0: normal memory */
	rp_mpu_region(0, RP_USER_ADDR, 0x2000, 3, 0);	/* RO, executable */
	rp_mpu_region(1, RP_USER_ADDR + 0x2000, 0x1000, 1, 1); /* RW, XN */
	/* Only the current process's stack is mapped in region 2. */
	if (rp_current_ustack != 0)
		rp_mpu_region(2, rp_current_ustack,
		    rp_current_ustack_size ? rp_current_ustack_size :
		    RP_USER_STACK_SIZE, 1, 1);
	else {
		MPU_RNR = 2;
		__asm __volatile("dsb" : : : "memory");
		MPU_RBAR = 0;
		MPU_RLAR = 0;
		__asm __volatile("dsb" : : : "memory");
	}
	{
		extern uint8_t __mpu_tramp_start[];
		rp_mpu_region(6, (uintptr_t)__mpu_tramp_start, 32, 3, 0);
	}
	MPU_CTRL = 5;		/* ENABLE | PRIVDEFENA */
	rp_dsb_isb();
}
static void
rp_mpu_set_user_stack(uintptr_t base)
{
	rp_current_ustack = base;
	rp_current_ustack_size = RP_USER_STACK_SIZE;
	rp_mpu_region(2, base, RP_USER_STACK_SIZE, 1, 1);
	rp_dsb_isb();
}

static bool
rp_user_range_ok(uintptr_t addr, size_t len)
{
	uintptr_t end = addr + len;
	int i;

	if (len == 0)
		return (true);
	if (end < addr)
		return (false);
	if (addr >= RP_USER_ADDR && end <= RP_USER_ADDR + 0x3000u)
		return (true);
	if (rp_current_ustack != 0 && addr >= rp_current_ustack &&
	    end <= rp_current_ustack + rp_current_ustack_size)
		return (true);
	(void)i;
	return (false);
}
static bool
rp_user_writable_ok(uintptr_t addr, size_t len)
{
	uintptr_t end = addr + len;
	int i;

	if (len == 0)
		return (true);
	if (end < addr)
		return (false);
	if (addr >= RP_USER_ADDR + 0x2000u &&
	    end <= RP_USER_ADDR + 0x3000u)
		return (true);
	if (rp_current_ustack != 0 && addr >= rp_current_ustack &&
	    end <= rp_current_ustack + rp_current_ustack_size)
		return (true);
	(void)i;
	return (false);
}
static bool
rp_user_str_ok(const char *s)
{
	uintptr_t addr = (uintptr_t)s;
	size_t i;

	for (i = 0; i < 256; i++) {
		if (!rp_user_range_ok(addr + i, 1))
			return (false);
		if (s[i] == '\0')
			return (true);
	}
	return (false);
}

struct rp_proc {
	int used;
	pid_t pid;
	pid_t ppid;
	pid_t pgid;
	pid_t sid;
	int state;
	int exit_status;
	volatile uint32_t sigpending;
	uint32_t sigmask;
	struct {
		uint32_t handler;
		uint32_t flags;
		uint32_t mask;
	} sigact[32];
	int vfork_wait;
	uint8_t *ustack;
	size_t ustack_size;
	struct rp_file files[RP_MAXFD];
	struct rp_fork_resume resume;
};
static struct rp_proc rp_procs[RP_MAXPROC];
static struct rp_proc *rp_main_proc;
static int rp_wait_chan;

static struct rp_proc *
rp_proc_of_thread(struct thread *td)
{
	int i;

	if (td != NULL && td->td_proc != NULL) {
		for (i = 1; i < RP_MAXPROC; i++) {
			if (rp_procs[i].used &&
			    rp_procs[i].pid == td->td_proc->p_pid)
				return (&rp_procs[i]);
		}
		if (rp_user_proc != NULL && td->td_proc == rp_user_proc) {
			for (i = 1; i < RP_MAXPROC; i++) {
				if (!rp_procs[i].used) {
					bzero(&rp_procs[i],
					    sizeof(rp_procs[i]));
					rp_procs[i].used = 1;
					rp_procs[i].pid =
					    td->td_proc->p_pid;
					rp_procs[i].ppid = 0;
					rp_procs[i].pgid =
					    rp_procs[i].pid;
					rp_procs[i].sid =
					    rp_procs[i].pid;
					rp_procs[i].state =
					    RP_PS_RUNNING;
					rp_procs[i].ustack =
					    rp_user_stacks[i - 1];
					rp_procs[i].ustack_size =
					    RP_USER_STACK_SIZE;
					rp_main_proc = &rp_procs[i];
					return (&rp_procs[i]);
				}
			}
		}
	}
	return (&rp_procs[0]);
}

static struct rp_file *
rp_files_current(void)
{
	return (rp_proc_of_thread(curthread)->files);
}

static struct rp_proc *
rp_proc_find(pid_t pid)
{
	int i;

	for (i = 1; i < RP_MAXPROC; i++) {
		if (rp_procs[i].used &&
		    rp_procs[i].state == RP_PS_RUNNING &&
		    rp_procs[i].pid == pid)
			return (&rp_procs[i]);
	}
	return (NULL);
}

/* Called by cpu_switch before switching to a new thread. */
void
rp_mpu_switch_thread(struct thread *td)
{
	struct rp_proc *p;

	if (td == NULL)
		return;
	p = rp_proc_of_thread(td);
	if (p != &rp_procs[0] && p->ustack != NULL)
		rp_mpu_set_user_stack((uintptr_t)p->ustack);
}


static bool
rp_user_argv_ok(char *const *v)
{
	int i;

	if (v == NULL)
		return (true);
	for (i = 0; i < RP_EXEC_MAXARG; i++) {
		uintptr_t ep = (uintptr_t)&v[i];
		char *p;

		if (!rp_user_range_ok(ep, sizeof(*v)))
			return (false);
		p = v[i];
		if (p == NULL)
			return (true);
		if (!rp_user_str_ok(p))
			return (false);
	}
	return (true);
}

static struct vop_vector *
rp_vops(void)
{
	return (&rp_ramfs_vnodeops);
}

static void
rp_vnode_init(struct rp_inode *ino)
{
	bzero(&ino->vn, sizeof(ino->vn));
	ino->vn.v_type = ino->type;
	ino->vn.v_op = rp_vops();
	ino->vn.v_data = ino;
	ino->vn.v_mount = &rp_mount;
	ino->vn.v_usecount = 1;
	ino->vn.v_holdcnt = 1;
	ino->vn.v_vnlock = &ino->vn.v_lock;
	ino->vn.v_state = VSTATE_CONSTRUCTED;
}

static int
rp_vnode_getattr(struct vop_getattr_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct rp_inode *ino = vp->v_data;
	struct vattr *vap = ap->a_vap;
	int id = (int)(ino - rp_inodes) + 1;

	bzero(vap, sizeof(*vap));
	vap->va_type = ino->type;
	vap->va_mode = (ino->type == VDIR) ? 0755 :
	    (ino->type == VCHR ? 0666 : 0644);
	vap->va_nlink = (ino->type == VDIR) ? 2 : 1;
	vap->va_uid = 0;
	vap->va_gid = 0;
	vap->va_fsid = 1;
	vap->va_fileid = id;
	vap->va_size = (ino->type == VDIR) ? 512 : ino->size;
	vap->va_blocksize = 512;
	vap->va_bytes = (ino->type == VDIR) ? 512 : ino->size;
	return (0);
}

static int
rp_vnode_lookup(struct vop_lookup_args *ap)
{
	struct vnode *dvp = ap->a_dvp;
	struct rp_inode *dino = dvp->v_data;
	struct componentname *cnp = ap->a_cnp;
	const char *name = cnp->cn_nameptr;
	size_t len = (size_t)cnp->cn_namelen;
	struct rp_inode *ino;
	int i;

	if (dino->type != VDIR)
		return (ENOTDIR);
	if (len == 1 && name[0] == '.') {
		*ap->a_vpp = dvp;
		return (0);
	}
	if (len == 2 && name[0] == '.' && name[1] == '.') {
		*ap->a_vpp = &dino->parent->vn;
		return (0);
	}
	for (i = 0; i < RP_RAMFS_INODES; i++) {
		ino = &rp_inodes[i];
		if (!ino->used || ino->parent != dino || ino == rp_root)
			continue;
		if (strlen(ino->name) == len &&
		    memcmp(ino->name, name, len) == 0) {
			*ap->a_vpp = &ino->vn;
			return (0);
		}
	}
	return (ENOENT);
}

static struct rp_inode *
rp_inode_alloc(struct rp_inode *parent, const char *name, size_t namelen,
    __enum_uint8(vtype) type)
{
	struct rp_inode *ino;
	int i;

	if (parent == NULL || parent->type != VDIR || namelen == 0 ||
	    namelen > NAME_MAX)
		return (NULL);
	for (i = 0; i < RP_RAMFS_INODES; i++) {
		ino = &rp_inodes[i];
		if (!ino->used) {
			bzero(ino, sizeof(*ino));
			ino->used = 1;
			ino->type = type;
			ino->parent = parent;
			memcpy(ino->name, name, namelen);
			ino->name[namelen] = '\0';
			rp_vnode_init(ino);
			return (ino);
		}
	}
	return (NULL);
}

static struct rp_inode *
rp_inode_alloc_dev(struct rp_inode *parent, const char *name, int dev)
{
	struct rp_inode *ino = rp_inode_alloc(parent, name, strlen(name),
	    VCHR);

	if (ino != NULL)
		ino->dev = dev;
	return (ino);
}

static int
rp_vnode_create(struct vop_create_args *ap)
{
	struct rp_inode *dino = ap->a_dvp->v_data;
	struct rp_inode *ino;
	struct componentname *cnp = ap->a_cnp;

	ino = rp_inode_alloc(dino, cnp->cn_nameptr, cnp->cn_namelen, VREG);
	if (ino == NULL)
		return (ENOSPC);
	*ap->a_vpp = &ino->vn;
	return (0);
}

static int
rp_vnode_mkdir(struct vop_mkdir_args *ap)
{
	struct rp_inode *dino = ap->a_dvp->v_data;
	struct rp_inode *ino;
	struct componentname *cnp = ap->a_cnp;

	ino = rp_inode_alloc(dino, cnp->cn_nameptr, cnp->cn_namelen, VDIR);
	if (ino == NULL)
		return (ENOSPC);
	*ap->a_vpp = &ino->vn;
	return (0);
}

static int
rp_vnode_remove(struct vop_remove_args *ap)
{
	struct rp_inode *dino = ap->a_dvp->v_data;
	struct rp_inode *ino = ap->a_vp->v_data;
	struct componentname *cnp = ap->a_cnp;
	size_t len = (size_t)cnp->cn_namelen;

	if (ino == dino || ino == NULL || ino->parent != dino)
		return (EINVAL);
	if (strlen(ino->name) != len ||
	    memcmp(ino->name, cnp->cn_nameptr, len) != 0)
		return (ENOENT);
	if (ino->type == VDIR) {
		/* Non-empty directories cannot be removed. */
		int i;
		for (i = 0; i < RP_RAMFS_INODES; i++)
			if (rp_inodes[i].used &&
			    rp_inodes[i].parent == ino)
				return (ENOTEMPTY);
	}
	ino->used = 0;
	return (0);
}

static int
rp_vnode_setattr(struct vop_setattr_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct rp_inode *ino = vp->v_data;
	struct vattr *vap = ap->a_vap;

	if (vap->va_size != (u_quad_t)VNOVAL) {
		if (ino->type != VREG)
			return (ino->type == VDIR ? EISDIR : EINVAL);
		if (vap->va_size > RP_RAMFS_DATA)
			return (EFBIG);
		if (vap->va_size < ino->size)
			ino->size = (size_t)vap->va_size;
		else if (vap->va_size > ino->size) {
			bzero(ino->data + ino->size,
			    (size_t)vap->va_size - ino->size);
			ino->size = (size_t)vap->va_size;
		}
	}
	return (0);
}

static int
rp_vnode_rename(struct vop_rename_args *ap)
{
	struct rp_inode *fdino = ap->a_fdvp->v_data;
	struct rp_inode *fino = ap->a_fvp->v_data;
	struct rp_inode *tdino = ap->a_tdvp->v_data;
	struct rp_inode *tino = ap->a_tvp != NULL ?
	    ap->a_tvp->v_data : NULL;
	struct componentname *fcnp = ap->a_fcnp;
	struct componentname *tcnp = ap->a_tcnp;
	struct rp_inode *p;
	size_t flen = (size_t)fcnp->cn_namelen;
	size_t tlen = (size_t)tcnp->cn_namelen;
	int i;

	if (fdino->type != VDIR || tdino->type != VDIR)
		return (ENOTDIR);
	if (fino == NULL || fino == rp_root || fino->parent != fdino)
		return (EINVAL);
	if (strlen(fino->name) != flen ||
	    memcmp(fino->name, fcnp->cn_nameptr, flen) != 0)
		return (ENOENT);
	if (tlen == 0 || tlen > NAME_MAX)
		return (tlen == 0 ? ENOENT : ENAMETOOLONG);
	if ((tlen == 1 && tcnp->cn_nameptr[0] == '.') ||
	    (tlen == 2 && tcnp->cn_nameptr[0] == '.' &&
	    tcnp->cn_nameptr[1] == '.'))
		return (EINVAL);
	/* Do not move a directory into itself or one of its descendants. */
	for (p = tdino; ; p = p->parent) {
		if (p == fino)
			return (EINVAL);
		if (p == rp_root || p == p->parent)
			break;
	}
	if (tino == fino) {
		if (tdino == fdino && tlen == flen &&
		    memcmp(fino->name, tcnp->cn_nameptr, tlen) == 0)
			return (0);
		return (EINVAL);
	}
	if (tino != NULL) {
		if (tino == rp_root || tino->parent != tdino)
			return (EINVAL);
		if (tino->type == VDIR && fino->type != VDIR)
			return (EISDIR);
		if (tino->type != VDIR && fino->type == VDIR)
			return (ENOTDIR);
		if (tino->type == VDIR) {
			for (i = 0; i < RP_RAMFS_INODES; i++)
				if (rp_inodes[i].used &&
				    rp_inodes[i].parent == tino)
					return (ENOTEMPTY);
		}
		tino->used = 0;
	}
	fino->parent = tdino;
	bzero(fino->name, sizeof(fino->name));
	memcpy(fino->name, tcnp->cn_nameptr, tlen);
	fino->name[tlen] = '\0';
	rp_ncache_flush();
	return (0);
}

static int
rp_vnode_read(struct vop_read_args *ap)
{
	struct rp_inode *ino = ap->a_vp->v_data;
	struct uio *uio = ap->a_uio;
	off_t off = uio->uio_offset;
	size_t n;

	if (ino->type == VCHR) {
		extern int rp_console_getc(char *);
		char ch;
		uint8_t zero[64];

		if (ino->dev == RPDEV_NULL)
			return (0);
		if (ino->dev == RPDEV_ZERO) {
			bzero(zero, sizeof(zero));
			while (uio->uio_resid > 0) {
				int chunk = (int)((size_t)uio->uio_resid >
				    sizeof(zero) ? sizeof(zero) :
				    (size_t)uio->uio_resid);
				int err = uiomove(zero, chunk, uio);
				if (err != 0)
					return (err);
			}
			return (0);
		}
		if (ino->dev == RPDEV_CONSOLE) {
			if (!rp_console_getc(&ch))
				return (0);
			return (uiomove(&ch, 1, uio));
		}
		return (EIO);
	}
	if (ino->type != VREG)
		return (EISDIR);
	if (off < 0)
		return (EINVAL);
	if ((size_t)off >= ino->size)
		return (0);
	n = ino->size - (size_t)off;
	if (n > (size_t)uio->uio_resid)
		n = (size_t)uio->uio_resid;
	return (uiomove(ino->data + off, (int)n, uio));
}

static int
rp_vnode_write(struct vop_write_args *ap)
{
	struct rp_inode *ino = ap->a_vp->v_data;
	struct uio *uio = ap->a_uio;
	off_t off = uio->uio_offset;
	size_t n, oldresid;
	int err;

	if (ino->type == VCHR) {
		char buf[64];
		while (uio->uio_resid > 0) {
			int chunk = (int)((size_t)uio->uio_resid >
			    sizeof(buf) ? sizeof(buf) : (size_t)uio->uio_resid);
			err = uiomove(buf, chunk, uio);
			if (err != 0)
				return (err);
			if (ino->dev == RPDEV_CONSOLE) {
				int i;
				for (i = 0; i < chunk; i++)
					cnputc((unsigned char)buf[i]);
			} else if (ino->dev != RPDEV_NULL &&
			    ino->dev != RPDEV_ZERO) {
				return (EIO);
			}
		}
		return (0);
	}
	if (ino->type != VREG)
		return (EISDIR);
	if (off < 0)
		return (EINVAL);
	if ((size_t)off >= RP_RAMFS_DATA)
		return (EFBIG);
	if ((size_t)off > ino->size)
		bzero(ino->data + ino->size, (size_t)off - ino->size);
	n = RP_RAMFS_DATA - (size_t)off;
	if (n > (size_t)uio->uio_resid)
		n = (size_t)uio->uio_resid;
	oldresid = (size_t)uio->uio_resid;
	err = uiomove(ino->data + off, (int)n, uio);
	if (err != 0)
		return (err);
	if ((size_t)off + (oldresid - (size_t)uio->uio_resid) > ino->size)
		ino->size = (size_t)off + (oldresid - (size_t)uio->uio_resid);
	return (0);
}

static int
rp_vnode_readdir(struct vop_readdir_args *ap)
{
	struct vnode *vp = ap->a_vp;
	struct rp_inode *dino = vp->v_data;
	struct uio *uio = ap->a_uio;
	struct dirent de;
	struct rp_inode *ino;
	off_t idx = uio->uio_offset;
	int donespace = 0;
	int i, err;

	if (dino->type != VDIR)
		return (ENOTDIR);
	for (;; idx++) {
		const char *name = NULL;
		__enum_uint8(vtype) type = VREG;
		int found = 0;

		if (idx == 0) {
			name = ".";
			type = VDIR;
			found = 1;
		} else if (idx == 1) {
			name = "..";
			type = VDIR;
			found = 1;
		} else {
			int want = (int)(idx - 2);
			int seen = 0;
			for (i = 0; i < RP_RAMFS_INODES; i++) {
				ino = &rp_inodes[i];
				if (!ino->used || ino->parent != dino ||
				    ino == rp_root)
					continue;
				if (seen++ == want) {
					name = ino->name;
					type = ino->type;
					found = 1;
					break;
				}
			}
		}
		if (!found)
			break;
		bzero(&de, sizeof(de));
		de.d_fileno = (uint64_t)(idx + 1);
		de.d_off = idx + 1;
		de.d_type = (type == VDIR) ? DT_DIR : DT_REG;
		de.d_namlen = (uint16_t)strlen(name);
		de.d_reclen = (uint16_t)((__offsetof(struct dirent, d_name) +
		    de.d_namlen + 1 + 7) & ~7);
		strlcpy(de.d_name, name, sizeof(de.d_name));
		if ((size_t)uio->uio_resid < de.d_reclen) {
			donespace = 1;
			break;
		}
		err = uiomove(&de, de.d_reclen, uio);
		if (err != 0)
			return (err);
	}
	/* Exhausted the directory (and not merely out of buffer space). */
	if (ap->a_eofflag != NULL)
		*ap->a_eofflag = !donespace;
	return (0);
}



static int rp_vnode_open(struct vop_open_args *ap) { (void)ap; return (0); }
static int rp_vnode_close(struct vop_close_args *ap) { (void)ap; return (0); }
static int rp_vnode_access(struct vop_access_args *ap) { (void)ap; return (0); }
static int rp_vnode_inactive(struct vop_inactive_args *ap) { (void)ap; return (0); }
static int rp_vnode_reclaim(struct vop_reclaim_args *ap) { (void)ap; return (0); }

static void
rp_ramfs_init(void)
{
	struct rp_inode *hello;
	const char *msg = "hello from FreeBSD ramfs\n";

	bzero(rp_inodes, sizeof(rp_inodes));
	rp_ncache_flush();
	bzero(&rp_mount, sizeof(rp_mount));
	static const struct vop_vector ramfs_vops = {
		.vop_default = NULL,
		.vop_lookup = rp_vnode_lookup,
		.vop_create = rp_vnode_create,
		.vop_mkdir = rp_vnode_mkdir,
		.vop_remove = rp_vnode_remove,
		.vop_rename = rp_vnode_rename,
		.vop_setattr = rp_vnode_setattr,
		.vop_getattr = rp_vnode_getattr,
		.vop_read = rp_vnode_read,
		.vop_write = rp_vnode_write,
		.vop_readdir = rp_vnode_readdir,
		.vop_open = rp_vnode_open,
		.vop_close = rp_vnode_close,
		.vop_access = rp_vnode_access,
		.vop_inactive = rp_vnode_inactive,
		.vop_reclaim = rp_vnode_reclaim,
	};
	rp_ramfs_vnodeops = ramfs_vops;
	rp_root = &rp_inodes[0];
	rp_root->used = 1;
	rp_root->type = VDIR;
	strcpy(rp_root->name, "/");
	rp_root->parent = rp_root;
	rp_vnode_init(rp_root);
	hello = rp_inode_alloc(rp_root, "hello.txt", 9, VREG);
	if (hello != NULL) {
		memcpy(hello->data, msg, strlen(msg));
		hello->size = strlen(msg);
	}
	{
		struct rp_inode *bin = rp_inode_alloc(rp_root, "bin", 3,
		    VDIR);
		struct rp_inode *h;
		size_t hlen = (size_t)(rp_hello_blob_end -
		    rp_hello_blob_start);
		if (bin != NULL && (h = rp_inode_alloc(bin, "hello", 5,
		    VREG)) != NULL) {
			if (hlen > RP_RAMFS_DATA)
				hlen = RP_RAMFS_DATA;
			memcpy(h->data, rp_hello_blob_start, hlen);
			h->size = hlen;
		}
	}
	{
		struct rp_inode *dev = rp_inode_alloc(rp_root, "dev", 3,
		    VDIR);
		if (dev != NULL) {
			(void)rp_inode_alloc_dev(dev, "null", RPDEV_NULL);
			(void)rp_inode_alloc_dev(dev, "zero", RPDEV_ZERO);
			(void)rp_inode_alloc_dev(dev, "console",
			    RPDEV_CONSOLE);
		}
	}
	printf("rp2350: ramfs mounted on / (vnode/VOP)\n");
}

/* ---- FreeBSD ABI path walk / fd / syscalls ---- */
static int
rp_path_lookup(const char *path, int create, int mkdir, int wantdir,
    struct vnode **vpp, int *createdp)
{
	struct vnode *cur = &rp_root->vn;
	char name[NAME_MAX + 1];
	const char *p = path;
	int created = 0;
	int error;

	if (path == NULL || path[0] == '\0')
		return (ENOENT);
	if (p[0] == '/')
		p++;
	for (;;) {
		const char *start;
		size_t len;
		struct componentname cnp;
		struct vnode *vp;
		int last;

		while (*p == '/')
			p++;
		if (*p == '\0')
			break;
		start = p;
		while (*p != '\0' && *p != '/')
			p++;
		len = (size_t)(p - start);
		if (len > NAME_MAX)
			return (ENAMETOOLONG);
		memcpy(name, start, len);
		name[len] = '\0';
		while (*p == '/')
			p++;
		last = (*p == '\0');
		if (last && create && (strcmp(name, ".") == 0 ||
		    strcmp(name, "..") == 0))
			return (EEXIST);
		bzero(&cnp, sizeof(cnp));
		cnp.cn_nameptr = name;
		cnp.cn_namelen = (long)len;
		cnp.cn_nameiop = (last && create) ? CREATE : LOOKUP;
		if (!(last && create)) {
			struct rp_inode *hit = rp_ncache_get(cur->v_data,
			    name);
			if (hit != NULL) {
				cur = &hit->vn;
				continue;
			}
		}
		error = VOP_LOOKUP(cur, &vp, &cnp);
		if (error == 0 && !(last && create))
			rp_ncache_put(cur->v_data, name, vp->v_data);
		if (error == ENOENT && last && create) {
			struct vattr vap;
			bzero(&vap, sizeof(vap));
			vap.va_type = VREG;
			vap.va_mode = 0644;
			if (mkdir)
				error = VOP_MKDIR(cur, &vp, &cnp, &vap);
			else
				error = VOP_CREATE(cur, &vp, &cnp, &vap);
			if (error == 0) {
				created = 1;
				rp_ncache_flush();
			}
		}
		if (error != 0)
			return (error);
		cur = vp;
	}
	if (wantdir == 1 && cur->v_type != VDIR)
		return (ENOTDIR);
	if (wantdir == 0 && cur->v_type == VDIR)
		return (EISDIR);
	*vpp = cur;
	if (createdp != NULL)
		*createdp = created;
	return (0);
}

static void
rp_uio_init(struct uio *uio, struct iovec *iov, void *buf, size_t n,
    off_t off, int rw)
{
	bzero(uio, sizeof(*uio));
	iov->iov_base = buf;
	iov->iov_len = n;
	uio->uio_iov = iov;
	uio->uio_iovcnt = 1;
	uio->uio_offset = off;
	uio->uio_resid = (ssize_t)n;
	uio->uio_rw = rw;
	uio->uio_segflg = UIO_SYSSPACE;
	uio->uio_td = curthread;
}

static int
rp_sys_open(const char *path, int flags, int mode)
{
	struct vnode *vp;
	struct rp_inode *ino;
	int create = (flags & O_CREAT) != 0;
	int wantdir = (flags & O_DIRECTORY) != 0;
	int created = 0;
	struct rp_file *files = rp_files_current();
	int error, fd;

	error = rp_path_lookup(path, create, 0, wantdir, &vp, &created);
	if (error != 0)
		return (-error);
	if ((flags & O_EXCL) != 0 && created == 0 && create)
		return (-EEXIST);
	if ((flags & O_TRUNC) != 0 && vp->v_type == VREG) {
		ino = vp->v_data;
		ino->size = 0;
	}
	for (fd = 3; fd < RP_MAXFD; fd++)
		if (!files[fd].used)
			break;
	if (fd == RP_MAXFD)
		return (-EMFILE);
	files[fd].used = 1;
	files[fd].vp = vp;
	files[fd].flags = flags;
	files[fd].offset = 0;
	error = VOP_OPEN(vp, FREAD | FWRITE, NULL, curthread, NULL);
	if (error != 0) {
		files[fd].used = 0;
		return (-error);
	}
	return (fd);
}

static int
rp_sys_read(int fd, void *buf, size_t n)
{
	struct iovec iov;
	struct uio uio;
	struct rp_file *f, *files = rp_files_current();
	int error;
	size_t done;

	if (fd == 0)
		return (0);
	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	f = &files[fd];
	rp_uio_init(&uio, &iov, buf, n, f->offset, UIO_READ);
	error = VOP_READ(f->vp, &uio, 0, NULL);
	if (error != 0)
		return (-error);
	done = n - (size_t)uio.uio_resid;
	f->offset = uio.uio_offset;
	return ((int)done);
}

static int
rp_sys_write(int fd, const void *buf, size_t n)
{
	struct iovec iov;
	struct uio uio;
	struct rp_file *f;
	const char *c = buf;
	size_t i;
	struct rp_file *files = rp_files_current();
	int error;
	size_t done;

	if (fd == 1 || fd == 2) {
		for (i = 0; i < n; i++)
			cnputc(c[i]);
		return ((int)n);
	}
	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	f = &files[fd];
	if ((f->flags & O_ACCMODE) == O_RDONLY)
		return (-EBADF);
	rp_uio_init(&uio, &iov, (void *)(uintptr_t)buf, n, f->offset,
	    UIO_WRITE);
	error = VOP_WRITE(f->vp, &uio, 0, NULL);
	if (error != 0)
		return (-error);
	done = n - (size_t)uio.uio_resid;
	f->offset = uio.uio_offset;
	return ((int)done);
}

static int
rp_sys_close(int fd)
{
	struct rp_file *files = rp_files_current();

	if (fd < 3 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	VOP_CLOSE(files[fd].vp, files[fd].flags, NULL, curthread);
	files[fd].used = 0;
	return (0);
}

static int
rp_sys_getdirentries(int fd, void *buf, size_t n, int64_t *basep)
{
	struct iovec iov;
	struct uio uio;
	struct rp_file *f, *files = rp_files_current();
	int error, eofflag = 0;
	size_t done;

	if (fd < 3 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	f = &files[fd];
	rp_uio_init(&uio, &iov, buf, n, f->offset, UIO_READ);
	error = VOP_READDIR(f->vp, &uio, NULL, &eofflag, NULL, NULL);
	if (error != 0)
		return (-error);
	done = n - (size_t)uio.uio_resid;
	f->offset = uio.uio_offset;
	if (basep != NULL)
		*basep = f->offset;
	return ((int)done);
}

static off_t
rp_sys_lseek(int fd, off_t off, int whence)
{
	struct rp_file *files = rp_files_current();
	struct rp_file *f;
	off_t base;
	struct vnode *vp;
	struct rp_inode *ino;

	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	f = &files[fd];
	vp = f->vp;
	ino = vp->v_data;
	switch (whence) {
	case 0: /* SEEK_SET */
		base = 0;
		break;
	case 1: /* SEEK_CUR */
		base = f->offset;
		break;
	case 2: /* SEEK_END */
		base = vp->v_type == VREG ? (off_t)ino->size : 0;
		break;
	default:
		return (-EINVAL);
	}
	if (base + off < 0)
		return (-EINVAL);
	f->offset = base + off;
	return (f->offset);
}

static int
rp_fill_stat(struct vnode *vp, struct stat *sb)
{
	struct vattr vap;
	struct rp_inode *ino = vp->v_data;
	int error;

	bzero(&vap, sizeof(vap));
	error = VOP_GETATTR(vp, &vap, NULL);
	if (error != 0)
		return (-error);
	bzero(sb, sizeof(*sb));
	sb->st_dev = (dev_t)(ino - rp_inodes + 1);
	sb->st_ino = (ino_t)(ino - rp_inodes + 1);
	sb->st_nlink = 1;
	sb->st_mode = vap.va_mode;
	if (ino->type == VDIR)
		sb->st_mode |= S_IFDIR;
	else if (ino->type == VCHR)
		sb->st_mode |= S_IFCHR;
	else
		sb->st_mode |= S_IFREG;
	sb->st_size = vap.va_size;
	sb->st_blksize = 512;
	sb->st_blocks = howmany(vap.va_size, 512);
	return (0);
}

static int
rp_sys_fstat(int fd, struct stat *sb)
{
	struct rp_file *files = rp_files_current();

	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	return (rp_fill_stat(files[fd].vp, sb));
}

static int
rp_sys_fstatat(int dirfd, const char *path, struct stat *sb, int flags __unused)
{
	struct vnode *vp;
	int error;

	if (path == NULL || path[0] == '\0')
		return (-ENOENT);
	if (path[0] != '/' && dirfd != -2)	/* only AT_FDCWD absolute */
		return (-EINVAL);
	error = rp_path_lookup(path, 0, 0, 0, &vp, NULL);
	if (error != 0)
		return (-error);
	return (rp_fill_stat(vp, sb));
}

static int
rp_sys_unlink(const char *path, int mkdir)
{
	struct rp_inode *dino, *ino;
	struct vnode *vp;
	struct componentname cnp;
	const char *slash;
	char parent_path[128];
	char name[NAME_MAX + 1];
	size_t plen, nlen;
	int error;

	slash = strrchr(path, '/');
	if (slash == NULL) {
		strlcpy(parent_path, "/", sizeof(parent_path));
		strlcpy(name, path, sizeof(name));
	} else {
		plen = (size_t)(slash - path);
		if (plen == 0)
			strlcpy(parent_path, "/", sizeof(parent_path));
		else {
			if (plen >= sizeof(parent_path))
				return (-ENAMETOOLONG);
			memcpy(parent_path, path, plen);
			parent_path[plen] = '\0';
		}
		strlcpy(name, slash + 1, sizeof(name));
	}
	error = rp_path_lookup(parent_path, 0, 0, 1, &vp, NULL);
	if (error != 0)
		return (-error);
	dino = vp->v_data;
	error = rp_path_lookup(path, 0, 0, 0, &vp, NULL);
	if (error != 0)
		return (-error);
	ino = vp->v_data;
	if (mkdir && ino->type != VDIR)
		return (-ENOTDIR);
	if (!mkdir && ino->type == VDIR)
		return (-EISDIR);
	nlen = strlen(name);
	bzero(&cnp, sizeof(cnp));
	cnp.cn_nameptr = name;
	cnp.cn_namelen = (long)nlen;
	error = VOP_REMOVE(&dino->vn, vp, &cnp);
	if (error == 0)
		rp_ncache_flush();
	return (error != 0 ? -error : 0);
}

static int
rp_split_parent(const char *path, struct vnode **dvpp, char *name,
    size_t namecap)
{
	const char *slash = NULL;
	const char *parent_path;
	char parent_buf[128];
	size_t len, plen, nlen;
	int i, error;

	if (path == NULL || path[0] == '\0')
		return (ENOENT);
	len = strlen(path);
	while (len > 1 && path[len - 1] == '/')
		len--;
	if (len == 1 && path[0] == '/')
		return (EINVAL);
	for (i = 0; i < (int)len; i++) {
		if (path[i] == '/')
			slash = &path[i];
	}
	if (slash == NULL) {
		parent_path = "/";
		nlen = len;
		if (nlen >= namecap)
			return (ENAMETOOLONG);
		memcpy(name, path, nlen);
		name[nlen] = '\0';
	} else {
		plen = (size_t)(slash - path);
		if (plen == 0)
			parent_path = "/";
		else {
			if (plen >= sizeof(parent_buf))
				return (ENAMETOOLONG);
			memcpy(parent_buf, path, plen);
			parent_buf[plen] = '\0';
			parent_path = parent_buf;
		}
		nlen = len - plen - 1;
		if (nlen >= namecap)
			return (ENAMETOOLONG);
		memcpy(name, slash + 1, nlen);
		name[nlen] = '\0';
	}
	if (nlen == 0 || nlen > NAME_MAX)
		return (nlen == 0 ? ENOENT : ENAMETOOLONG);
	error = rp_path_lookup(parent_path, 0, 0, 1, dvpp, NULL);
	if (error != 0)
		return (error);
	return (0);
}

static int
rp_sys_rename(const char *from, const char *to)
{
	struct vnode *fdvp = NULL, *fvp = NULL, *tdvp = NULL, *tvp = NULL;
	struct componentname fcnp, tcnp;
	char fname[NAME_MAX + 1], tname[NAME_MAX + 1];
	int error;

	error = rp_split_parent(from, &fdvp, fname, sizeof(fname));
	if (error != 0)
		return (-error);
	error = rp_split_parent(to, &tdvp, tname, sizeof(tname));
	if (error != 0)
		return (-error);
	error = rp_path_lookup(from, 0, 0, -1, &fvp, NULL);
	if (error != 0)
		return (-error);
	bzero(&fcnp, sizeof(fcnp));
	fcnp.cn_nameptr = fname;
	fcnp.cn_namelen = (long)strlen(fname);
	fcnp.cn_nameiop = RENAME;
	bzero(&tcnp, sizeof(tcnp));
	tcnp.cn_nameptr = tname;
	tcnp.cn_namelen = (long)strlen(tname);
	tcnp.cn_nameiop = RENAME;
	error = VOP_LOOKUP(tdvp, &tvp, &tcnp);
	if (error == ENOENT) {
		tvp = NULL;
		error = 0;
	}
	if (error != 0)
		return (-error);
	error = VOP_RENAME(fdvp, fvp, &fcnp, tdvp, tvp, &tcnp, 0);
	return (error != 0 ? -error : 0);
}

static void
rp_fill_statfs(struct statfs *sbp)
{
	uint64_t used_blocks = 0;
	int used_inodes = 0;
	int i;

	bzero(sbp, sizeof(*sbp));
	for (i = 0; i < RP_RAMFS_INODES; i++) {
		if (!rp_inodes[i].used)
			continue;
		used_inodes++;
		if (rp_inodes[i].type == VREG)
			used_blocks += (rp_inodes[i].size + 511) / 512;
	}
	sbp->f_version = STATFS_VERSION;
	sbp->f_type = 0x52414d46;	/* "RAMF" */
	sbp->f_flags = MNT_LOCAL;
	sbp->f_bsize = 512;
	sbp->f_iosize = 512;
	sbp->f_blocks = ((uint64_t)RP_RAMFS_INODES * RP_RAMFS_DATA) / 512;
	sbp->f_bfree = sbp->f_blocks > used_blocks ?
	    sbp->f_blocks - used_blocks : 0;
	sbp->f_bavail = sbp->f_bfree;
	sbp->f_files = RP_RAMFS_INODES;
	sbp->f_ffree = RP_RAMFS_INODES - used_inodes;
	sbp->f_namemax = NAME_MAX;
	sbp->f_owner = 0;
	sbp->f_fsid.val[0] = 0x7069636f;
	sbp->f_fsid.val[1] = 0x32787364;
	strlcpy(sbp->f_fstypename, "ramfs", sizeof(sbp->f_fstypename));
	strlcpy(sbp->f_mntfromname, "ramfs", sizeof(sbp->f_mntfromname));
	strlcpy(sbp->f_mntonname, "/", sizeof(sbp->f_mntonname));
}

int
rp_vfs_statfs(const char *path, struct statfs *sbp)
{
	struct vnode *vp;
	int error;

	error = rp_path_lookup(path, 0, 0, -1, &vp, NULL);
	if (error != 0)
		return (-error);
	rp_fill_statfs(sbp);
	return (0);
}

int
rp_vfs_df(char *out, size_t cap)
{
	static struct statfs sb;
	int n;

	if (cap == 0)
		return (0);
	if (rp_vfs_statfs("/", &sb) != 0)
		return (-1);
	n = snprintf(out, cap,
	    "ramfs: %llu blocks of %llu bytes (%llu free), "
	    "%llu inodes (%llu free), namemax %u\n",
	    (unsigned long long)sb.f_blocks,
	    (unsigned long long)sb.f_bsize,
	    (unsigned long long)sb.f_bfree,
	    (unsigned long long)sb.f_files,
	    (unsigned long long)sb.f_ffree, sb.f_namemax);
	return (n);
}

int
rp_vfs_rename(const char *from, const char *to)
{
	return (rp_sys_rename(from, to));
}

static int
rp_sys_truncate_vnode(struct vnode *vp, off_t length)
{
	struct vattr vap;
	int error;

	if (length < 0)
		return (-EINVAL);
	if (vp->v_type == VDIR)
		return (-EISDIR);
	bzero(&vap, sizeof(vap));
	vap.va_size = (u_quad_t)length;
	error = VOP_SETATTR(vp, &vap, NULL);
	return (error != 0 ? -error : 0);
}

static int
rp_sys_truncate(const char *path, off_t length)
{
	struct vnode *vp;
	int error;

	error = rp_path_lookup(path, 0, 0, 0, &vp, NULL);
	if (error != 0)
		return (-error);
	return (rp_sys_truncate_vnode(vp, length));
}

static int
rp_sys_ftruncate(int fd, off_t length)
{
	struct rp_file *files = rp_files_current();
	struct rp_file *f;

	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	f = &files[fd];
	if ((f->flags & O_ACCMODE) == O_RDONLY)
		return (-EBADF);
	return (rp_sys_truncate_vnode(f->vp, length));
}

static int
rp_sys_statfs(const char *path, struct statfs *sbp)
{
	struct vnode *vp;
	int error;

	error = rp_path_lookup(path, 0, 0, -1, &vp, NULL);
	if (error != 0)
		return (-error);
	rp_fill_statfs(sbp);
	return (0);
}

static int
rp_sys_fstatfs(int fd, struct statfs *sbp)
{
	struct rp_file *files = rp_files_current();

	if (fd < 0 || fd >= RP_MAXFD || !files[fd].used)
		return (-EBADF);
	rp_fill_statfs(sbp);
	return (0);
}

static int
rp_sys_mkdir(const char *path)
{
	struct rp_inode *dino;
	struct vnode *dp, *newvp;
	struct componentname cnp;
	struct vattr vap;
	const char *slash;
	char parent_path[128];
	char name[NAME_MAX + 1];
	size_t plen;
	int error;

	slash = strrchr(path, '/');
	if (slash == NULL) {
		strlcpy(parent_path, "/", sizeof(parent_path));
		strlcpy(name, path, sizeof(name));
	} else {
		plen = (size_t)(slash - path);
		if (plen == 0)
			strlcpy(parent_path, "/", sizeof(parent_path));
		else {
			if (plen >= sizeof(parent_path))
				return (-ENAMETOOLONG);
			memcpy(parent_path, path, plen);
			parent_path[plen] = '\0';
		}
		strlcpy(name, slash + 1, sizeof(name));
	}
	if (name[0] == '\0')
		return (-ENOENT);
	error = rp_path_lookup(parent_path, 0, 0, 1, &dp, NULL);
	if (error != 0)
		return (-error);
	dino = dp->v_data;
	bzero(&cnp, sizeof(cnp));
	cnp.cn_nameptr = name;
	cnp.cn_namelen = (long)strlen(name);
	cnp.cn_nameiop = CREATE;
	bzero(&vap, sizeof(vap));
	vap.va_type = VDIR;
	vap.va_mode = 0755;
	error = VOP_MKDIR(&dino->vn, &newvp, &cnp, &vap);
	if (error == 0)
		rp_ncache_flush();
	return (error != 0 ? -error : 0);
}

struct rp_elf32_ehdr {
	uint8_t ident[16];
	uint16_t type, machine;
	uint32_t version, entry, phoff, shoff, flags;
	uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));

struct rp_elf32_phdr {
	uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
} __attribute__((packed));

static int
rp_elf_load(const uint8_t *data, size_t len, uintptr_t *entryp)
{
	const struct rp_elf32_ehdr *eh;
	unsigned i;

	if (len < sizeof(*eh))
		return (ENOEXEC);
	eh = (const struct rp_elf32_ehdr *)data;
	if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' ||
	    eh->ident[2] != 'L' || eh->ident[3] != 'F' ||
	    eh->ident[4] != 1 || eh->ident[5] != 1 ||
	    eh->type != 2 || eh->machine != 40)
		return (ENOEXEC);
	if (eh->phentsize < sizeof(struct rp_elf32_phdr) ||
	    eh->phoff > len || (size_t)eh->phnum * eh->phentsize >
	    len - eh->phoff)
		return (ENOEXEC);
	for (i = 0; i < eh->phnum; i++) {
		const struct rp_elf32_phdr *ph =
		    (const struct rp_elf32_phdr *)(data + eh->phoff +
		    (size_t)i * eh->phentsize);
		uintptr_t dst;

		if (ph->type != 1)	/* PT_LOAD */
			continue;
		if (ph->memsz < ph->filesz || ph->offset > len ||
		    ph->filesz > len - ph->offset)
			return (ENOEXEC);
		if (ph->vaddr < RP_USER_ADDR ||
		    ph->vaddr - RP_USER_ADDR > 0x3000 ||
		    ph->memsz > 0x3000 - (ph->vaddr - RP_USER_ADDR))
			return (ENOEXEC);
		dst = ph->vaddr;
		memcpy((void *)dst, data + ph->offset, ph->filesz);
		if (ph->memsz > ph->filesz)
			memset((void *)(dst + ph->filesz), 0,
			    ph->memsz - ph->filesz);
	}
	if (eh->entry < RP_USER_ADDR ||
	    eh->entry - RP_USER_ADDR >= 0x3000)
		return (ENOEXEC);
	*entryp = eh->entry;
	return (0);
}

static int
rp_exec_copy_str(const char *u, size_t *pos)
{
	size_t len = 0;

	if (*pos >= RP_EXEC_STR_MAX)
		return (ENOMEM);
	while (u[len] != '\0') {
		if (*pos + len + 1 >= RP_EXEC_STR_MAX)
			return (ENOMEM);
		len++;
	}
	memcpy(rp_exec_strbuf + *pos, u, len + 1);
	*pos += len + 1;
	return (0);
}

static int
rp_execve_flat(const char *path, char *const *argv, char *const *envp)
{
	struct vnode *vp;
	struct rp_inode *ino;
	size_t len, spos = 0;
	uintptr_t entry = RP_USER_ADDR;
	uintptr_t area = RP_USER_ADDR + RP_EXEC_AREA_OFF;
	char *ap, *ep;
	int error, i;

	error = rp_path_lookup(path, 0, 0, 0, &vp, NULL);
	if (error != 0)
		return (-error);
	ino = vp->v_data;
	if (ino->type != VREG)
		return (-EACCES);
	len = ino->size;
	if (len == 0 || len > 0x3000 || len > RP_EXEC_AREA_OFF)
		return (-ENOEXEC);
	rp_exec_argc = 0;
	rp_exec_envc = 0;
	if (argv != NULL) {
		for (i = 0; i < RP_EXEC_MAXARG && argv[i] != NULL; i++) {
			rp_exec_argoff[i] = (uint16_t)spos;
			error = rp_exec_copy_str(argv[i], &spos);
			if (error != 0)
				return (-error);
			rp_exec_argc++;
		}
	}
	if (envp != NULL) {
		for (i = 0; i < RP_EXEC_MAXARG && envp[i] != NULL; i++) {
			rp_exec_envoff[i] = (uint16_t)spos;
			error = rp_exec_copy_str(envp[i], &spos);
			if (error != 0)
				return (-error);
			rp_exec_envc++;
		}
	}
	rp_mpu_disable();
	memset((void *)RP_USER_ADDR, 0, 0x3000);
	if (len >= 4 && ino->data[0] == 0x7f && ino->data[1] == 'E' &&
	    ino->data[2] == 'L' && ino->data[3] == 'F') {
		error = rp_elf_load(ino->data, len, &entry);
		if (error != 0)
			return (-error);
	} else {
		memcpy((void *)RP_USER_ADDR, ino->data, len);
	}
	ap = (char *)area;
	memcpy(ap, rp_exec_strbuf, spos);
	rp_exec_argv = (uint32_t)(uintptr_t)(area + 0x400);
	rp_exec_envp = (uint32_t)(uintptr_t)(area + 0x440);
	for (i = 0; i < rp_exec_argc; i++) {
		((uint32_t *)(uintptr_t)rp_exec_argv)[i] =
		    (uint32_t)(area + rp_exec_argoff[i]);
	}
	((uint32_t *)(uintptr_t)rp_exec_argv)[rp_exec_argc] = 0;
	for (i = 0; i < rp_exec_envc; i++) {
		((uint32_t *)(uintptr_t)rp_exec_envp)[i] =
		    (uint32_t)(area + rp_exec_envoff[i]);
	}
	((uint32_t *)(uintptr_t)rp_exec_envp)[rp_exec_envc] = 0;
	memcpy((void *)RP_SIG_RESTORER_ADDR, rp_sig_restorer,
	    sizeof(rp_sig_restorer));
	__asm __volatile("dsb\n\tisb" : : : "memory");
	rp_mpu_enable();
	rp_exec_pending = entry | 1u;
	return (0);
}

int
rp_vfs_write_file(const char *path, const char *data, size_t len)
{
	int fd, n;

	if (len > RP_RAMFS_DATA)
		len = RP_RAMFS_DATA;
	fd = rp_sys_open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	if (fd < 0)
		return (fd);
	n = rp_sys_write(fd, data, len);
	(void)rp_sys_close(fd);
	if (n < 0)
		return (n);
	return ((size_t)n == len ? 0 : -EIO);
}

int
rp_vfs_mkdir(const char *path)
{
	return (rp_sys_mkdir(path));
}

int
rp_vfs_unlink(const char *path)
{
	return (rp_sys_unlink(path, 0));
}

int
rp_vfs_read_file(const char *path, char *out, size_t cap)
{
	struct vnode *vp;
	struct rp_inode *ino;
	int error;

	error = rp_path_lookup(path, 0, 0, 0, &vp, NULL);
	if (error != 0)
		return (-error);
	ino = vp->v_data;
	if (cap == 0)
		return (0);
	size_t n = ino->size;
	if (n > cap - 1)
		n = cap - 1;
	memcpy(out, ino->data, n);
	out[n] = '\0';
	return ((int)n);
}

int
rp_vfs_list_dir(const char *path, char *out, size_t cap)
{
	struct vnode *vp;
	struct rp_inode *dino;
	size_t used = 0;
	int error, i;

	if (cap == 0)
		return (0);
	out[0] = '\0';
	error = rp_path_lookup(path != NULL ? path : "/", 0, 0, 1, &vp, NULL);
	if (error != 0)
		return (-error);
	dino = vp->v_data;
	for (i = 0; i < RP_RAMFS_INODES; i++) {
		struct rp_inode *ino = &rp_inodes[i];
		if (!ino->used || ino->parent != dino || ino == rp_root)
			continue;
		size_t nl = strlen(ino->name);
		if (used + nl + 2 > cap)
			break;
		memcpy(out + used, ino->name, nl);
		used += nl;
		out[used++] = '\n';
	}
	out[used] = '\0';
	return ((int)used);
}

struct rp_sys_args {
	register_t a[6];
};

static int
rp_sys_ret(long ret)
{
	if (ret < 0)
		return ((int)-ret);
	curthread->td_retval[0] = (register_t)ret;
	return (0);
}

static int rp_getpid_sys(struct thread *td, void *uap __unused)
{
	td->td_retval[0] = td->td_proc != NULL ? td->td_proc->p_pid : 1;
	return (0);
}
static int rp_getuid_sys(struct thread *td, void *uap __unused) { td->td_retval[0] = 0; return (0); }
static int rp_geteuid_sys(struct thread *td, void *uap __unused) { td->td_retval[0] = 0; return (0); }
static int rp_getppid_sys(struct thread *td, void *uap __unused)
{
	td->td_retval[0] = (td->td_proc != NULL &&
	    td->td_proc->p_pptr != NULL) ? td->td_proc->p_pptr->p_pid : 0;
	return (0);
}

static uint32_t
rp_sig_bit(int sig)
{
	return (1u << (sig - 1));
}

static int
rp_sig_next(struct rp_proc *p, int include_masked)
{
	uint32_t pend, killb;
	int i;

	if (p == &rp_procs[0])
		return (0);
	killb = rp_sig_bit(9);	/* SIGKILL cannot be blocked */
	pend = p->sigpending & (include_masked ? ~0u :
	    (~p->sigmask)
	    );
	pend |= p->sigpending & killb;
	for (i = 1; i <= 31; i++) {
		if (pend & rp_sig_bit(i))
			return (i);
	}
	return (0);
}

static int
rp_sig_is_ignored(int sig)
{
	return (sig == 20 || sig == 19 || sig == 16 || sig == 28);
}

struct rp_sigframe {
	uint32_t magic;
	uint32_t orig_sp;
	uint32_t hw[8];
	uint32_t r4[8];
	uint32_t mask;
};
static int rp_sigreturn_active;
static uint32_t rp_sigreturn_orig_sp;
static uint32_t rp_sigreturn_hw[8];
static uint32_t rp_sigreturn_r4[8];

static void
rp_sig_set_psp(uint32_t v)
{
	__asm __volatile("msr psp, %0\n\tisb" : : "r" (v) : "memory");
}

static void rp_proc_terminate(struct thread *td, int sig);

static int
rp_deliver_signal(uint32_t *saved, uint32_t *hw)
{
	struct rp_proc *p = rp_proc_of_thread(curthread);
	struct rp_sigframe *sf;
	uintptr_t orig_sp, frame_addr, base;
	uint32_t bit, handler;
	int sig;

	if (p == &rp_procs[0])
		return (0);
	for (;;) {
		sig = rp_sig_next(p, 0);
		if (sig == 0)
			return (0);
		bit = rp_sig_bit(sig);
		handler = p->sigact[sig].handler;
		if (sig != 9 && handler == 1) {	/* SIG_IGN */
			p->sigpending &= ~bit;
			continue;
		}
		if (sig == 9 || handler == 0) {
			if (sig != 9 && rp_sig_is_ignored(sig)) {
				p->sigpending &= ~bit;
				continue;
			}
			p->sigpending &= ~bit;
			rp_proc_terminate(curthread, sig);
		}
		orig_sp = (uintptr_t)hw + 32 +
		    ((hw[7] & 0x200) != 0 ? 4 : 0);
		if ((handler & ~1u) < RP_USER_ADDR ||
		    (handler & ~1u) >= RP_USER_ADDR + 0x2000u ||
		    orig_sp < sizeof(struct rp_sigframe) ||
		    rp_current_ustack == 0) {
			p->sigpending &= ~bit;
			rp_proc_terminate(curthread, 9);
		}
		frame_addr = (orig_sp - sizeof(struct rp_sigframe)) & ~7u;
		if (frame_addr < rp_current_ustack ||
		    frame_addr + sizeof(struct rp_sigframe) > orig_sp ||
		    frame_addr - 32 < rp_current_ustack) {
			p->sigpending &= ~bit;
			rp_proc_terminate(curthread, 9);
		}
		sf = (struct rp_sigframe *)frame_addr;
		sf->magic = 0x53494746u;
		sf->orig_sp = (uint32_t)orig_sp;
		memcpy(sf->hw, hw, sizeof(sf->hw));
		memcpy(sf->r4, saved, sizeof(sf->r4));
		sf->mask = p->sigmask;
		p->sigpending &= ~bit;
		if ((p->sigact[sig].flags & 0x10) == 0)	/* SA_NODEFER */
			p->sigmask |= bit;
		p->sigmask |= p->sigact[sig].mask;
		if ((p->sigact[sig].flags & 0x4) != 0)	/* SA_RESETHAND */
			p->sigact[sig].handler = 0;
		base = frame_addr - 32;
		((uint32_t *)base)[0] = (uint32_t)sig;
		((uint32_t *)base)[1] = 0;
		((uint32_t *)base)[2] = 0;
		((uint32_t *)base)[3] = 0;
		((uint32_t *)base)[4] = 0;
		((uint32_t *)base)[5] = RP_SIG_RESTORER_ADDR | 1u;
		((uint32_t *)base)[6] = handler;
		((uint32_t *)base)[7] = 0x01000000u;	/* Thumb */
		rp_sig_set_psp((uint32_t)base);
		return (1);
	}
}

static void
rp_proc_terminate(struct thread *td, int sig)
{
	struct rp_proc *p = rp_proc_of_thread(td);

	if (p != &rp_procs[0]) {
		p->state = RP_PS_EXITED;
		p->exit_status = sig & 0x7f;
		p->sigpending &= ~rp_sig_bit(sig);
		wakeup(&rp_wait_chan);
	}
	if (p == rp_main_proc) {
		rp_user_done = 1;
		rp_user_exit_code = 128 + (sig & 0x7f);
		printf("rp2350: userland killed by signal %d\n", sig);
	} else {
		printf("rp2350: child pid=%d killed by signal %d\n",
		    td->td_proc != NULL ? td->td_proc->p_pid : -1, sig);
	}
	for (;;)
		tsleep(&rp_wait_chan, PNOLOCK, "uexit", 0);
}

static int
rp_kill_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *cur = rp_proc_of_thread(td);
	struct rp_proc *target = NULL;
	pid_t pid = (pid_t)a->a[0];
	int sig = (int)a->a[1];
	int i;

	if (sig < 0 || sig > 31)
		return (EINVAL);
	if (pid < 0) {
		/* Send to the process group whose id is -pid. */
		int found = 0;

		for (i = 1; i < RP_MAXPROC; i++) {
			if (rp_procs[i].used &&
			    rp_procs[i].state == RP_PS_RUNNING &&
			    rp_procs[i].pgid == -pid) {
				if (sig != 0)
					rp_procs[i].sigpending |=
					    rp_sig_bit(sig);
				found = 1;
			}
		}
		if (!found)
			return (ESRCH);
		if (sig != 0)
			wakeup(&rp_wait_chan);
		td->td_retval[0] = 0;
		return (0);
	}
	if (pid == 0)
		target = cur;
	else
		target = rp_proc_find(pid);
	if (target == NULL || target == &rp_procs[0])
		return (ESRCH);
	if (sig == 0)
		return (0);
	target->sigpending |= rp_sig_bit(sig);
	if (target == cur)
		return (0);
	wakeup(&rp_wait_chan);
	td->td_retval[0] = 0;
	return (0);
}

static int
rp_sigaction_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *p = rp_proc_of_thread(td);
	uint8_t ubuf[24], obuf[24];
	int sig = (int)a->a[0];
	uint32_t handler, flags, mask;
	int i;

	if (sig < 1 || sig > 31)
		return (EINVAL);
	if (p == &rp_procs[0])
		return (EINVAL);
	if (a->a[1] != 0 &&
	    !rp_user_range_ok((uintptr_t)a->a[1], sizeof(ubuf)))
		return (EFAULT);
	if (a->a[2] != 0 &&
	    !rp_user_writable_ok((uintptr_t)a->a[2], sizeof(obuf)))
		return (EFAULT);
	if (a->a[2] != 0) {
		bzero(obuf, sizeof(obuf));
		memcpy(obuf + 0, &p->sigact[sig].handler, 4);
		memcpy(obuf + 4, &p->sigact[sig].flags, 4);
		memcpy(obuf + 8, &p->sigact[sig].mask, 4);
		memcpy((void *)(uintptr_t)a->a[2], obuf, sizeof(obuf));
	}
	if (a->a[1] != 0) {
		memcpy(ubuf, (const void *)(uintptr_t)a->a[1], sizeof(ubuf));
		memcpy(&handler, ubuf + 0, 4);
		memcpy(&flags, ubuf + 4, 4);
		memcpy(&mask, ubuf + 8, 4);
		if (handler != 0 && handler != 1 &&
		    ((handler & ~1u) < RP_USER_ADDR ||
		    (handler & ~1u) >= RP_USER_ADDR + 0x2000u))
			return (EFAULT);
		p->sigact[sig].handler = handler;
		p->sigact[sig].flags = flags;
		p->sigact[sig].mask = mask;
		(void)i;
	}
	return (0);
}

static int
rp_sigprocmask_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *p = rp_proc_of_thread(td);
	uint8_t buf[16];
	uint32_t set = 0, old;
	int how = (int)a->a[0];

	if (p == &rp_procs[0])
		return (EINVAL);
	if (a->a[1] != 0 &&
	    !rp_user_range_ok((uintptr_t)a->a[1], sizeof(buf)))
		return (EFAULT);
	if (a->a[2] != 0 &&
	    !rp_user_writable_ok((uintptr_t)a->a[2], sizeof(buf)))
		return (EFAULT);
	old = p->sigmask;
	if (a->a[2] != 0) {
		bzero(buf, sizeof(buf));
		memcpy(buf, &old, 4);
		memcpy((void *)(uintptr_t)a->a[2], buf, sizeof(buf));
	}
	if (a->a[1] != 0) {
		memcpy(buf, (const void *)(uintptr_t)a->a[1], sizeof(buf));
		memcpy(&set, buf, 4);
		set &= 0x7ffffffeu;	/* signals 1..31 */
		if (how == 0)		/* SIG_BLOCK */
			p->sigmask |= set;
		else if (how == 1)	/* SIG_UNBLOCK */
			p->sigmask &= ~set;
		else if (how == 2)	/* SIG_SETMASK */
			p->sigmask = set;
		else
			return (EINVAL);
	}
	return (0);
}

static int
rp_sigreturn_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *p = rp_proc_of_thread(td);
	struct rp_sigframe sf;

	if (p == &rp_procs[0] ||
	    !rp_user_range_ok((uintptr_t)a->a[0], sizeof(sf)))
		return (EFAULT);
	memcpy(&sf, (const void *)(uintptr_t)a->a[0], sizeof(sf));
	if (sf.magic != 0x53494746u)
		return (EINVAL);
	p->sigmask = sf.mask;
	rp_sigreturn_orig_sp = sf.orig_sp;
	memcpy(rp_sigreturn_hw, sf.hw, sizeof(rp_sigreturn_hw));
	memcpy(rp_sigreturn_r4, sf.r4, sizeof(rp_sigreturn_r4));
	rp_sigreturn_active = 1;
	return (0);
}

static int
rp_exit_sys(struct thread *td, void *uap)
{
	struct rp_proc *p = rp_proc_of_thread(td);
	struct rp_sys_args *a = uap;
	int code = (int)a->a[0];

	if (p != &rp_procs[0]) {
		p->state = RP_PS_EXITED;
		p->exit_status = (code & 0xff) << 8;
		wakeup(&rp_wait_chan);
	}
	if (p == rp_main_proc) {
		rp_user_exit_code = code;
		rp_user_done = 1;
		printf("rp2350: userland exit(%d)\n", code);
		if (code == 0)
			printf("rp2350: VFS/ramfs/syscall/userland self-test passed\n");
		/* Unprivileged userland cannot return to a kernel exit stub. */
		for (;;)
			tsleep(&rp_wait_chan, PNOLOCK, "uexit", 0);
	} else {
		printf("rp2350: child pid=%d exit(%d)\n",
		    td->td_proc != NULL ? td->td_proc->p_pid : -1, code);
		for (;;)
			tsleep(&rp_wait_chan, PNOLOCK, "uexit", 0);
	}
	td->td_retval[0] = 0;
	return (0);
}

static void
rp_vfs_fork_placeholder(void *arg __unused)
{
	for (;;)
		tsleep(&rp_wait_chan, PNOLOCK, "fork", 0);
}

static int
rp_fork_do(struct thread *td, int is_vfork)
{
	struct rp_proc *pp = rp_proc_of_thread(td);
	struct rp_proc *cp = NULL;
	struct proc *newp = NULL;
	struct thread *newtd = NULL;
	uint32_t *hw, *saved = rp_svc_saved;
	uintptr_t parent_user_sp, child_user_sp, parent_top;
	size_t used;
	int error, i;

	for (i = 1; i < RP_MAXPROC; i++) {
		if (!rp_procs[i].used) {
			cp = &rp_procs[i];
			break;
		}
	}
	if (cp == NULL)
		return (EAGAIN);
	if (saved == NULL)
		return (EINVAL);
	if (rp_svc_hw == NULL)
		return (EINVAL);
	hw = rp_svc_hw;
	error = kproc_kthread_add(rp_vfs_fork_placeholder, NULL, &newp,
	    &newtd, RFSTOPPED, 0, "fork", "fork");
	if (error != 0)
		return (error);
	if (td->td_proc != NULL)
		newp->p_pptr = td->td_proc;
	bzero(cp, sizeof(*cp));
	cp->used = 1;
	cp->pid = newp->p_pid;
	cp->ppid = td->td_proc != NULL ? td->td_proc->p_pid : 0;
	cp->pgid = pp->pgid;
	cp->sid = pp->sid;
	cp->state = RP_PS_RUNNING;
	memcpy(cp->files, pp->files, sizeof(cp->files));
	bzero(&cp->resume, sizeof(cp->resume));
	cp->resume.r0 = 0;
	cp->resume.r1 = hw[1];
	cp->resume.r2 = hw[2];
	cp->resume.r3 = hw[3];
	cp->resume.r12 = hw[4];
	cp->resume.lr = hw[5];
	cp->resume.pc = hw[6];
	cp->resume.apsr = hw[7];
	cp->resume.r4 = saved[0];
	cp->resume.r5 = saved[1];
	cp->resume.r6 = saved[2];
	cp->resume.r7 = saved[3];
	cp->resume.r8 = saved[4];
	cp->resume.r9 = saved[5];
	cp->resume.r10 = saved[6];
	cp->resume.r11 = saved[7];
	cp->ustack = rp_user_stacks[i - 1];
	cp->ustack_size = RP_USER_STACK_SIZE;
	parent_user_sp = (uintptr_t)hw + 32 +
	    ((hw[7] & 0x200) != 0 ? 4 : 0);	/* stacked xPSR STKALIGN */
	if (pp->ustack == NULL || pp->ustack_size == 0 ||
	    parent_user_sp < (uintptr_t)pp->ustack ||
	    parent_user_sp > (uintptr_t)pp->ustack + pp->ustack_size) {
		cp->used = 0;
		return (EFAULT);
	}
	parent_top = (uintptr_t)pp->ustack + pp->ustack_size;
	used = (size_t)(parent_top - parent_user_sp);
	if (used + 64 > cp->ustack_size) {
		cp->used = 0;
		return (ENOMEM);
	}
	child_user_sp = (uintptr_t)cp->ustack + cp->ustack_size - used;
	memcpy((void *)child_user_sp, (const void *)parent_user_sp, used);
	cp->resume.sp = (uint32_t)child_user_sp;
	if (rp_kthread_fork_prepare_psp(newtd, &cp->resume) != 0) {
		cp->used = 0;
		return (ENOMEM);
	}
	if (is_vfork)
		cp->vfork_wait = 1;
	rp_kthread_schedule(newtd);
	if (is_vfork) {
		while (cp->used && cp->state != RP_PS_EXITED &&
		    cp->vfork_wait)
			tsleep(&rp_wait_chan, PNOLOCK, "vfork", 0);
	}
	td->td_retval[0] = cp->pid;
	return (0);
}

static int
rp_fork_sys(struct thread *td, void *uap __unused)
{
	return (rp_fork_do(td, 0));
}

static int
rp_vfork_sys(struct thread *td, void *uap __unused)
{
	return (rp_fork_do(td, 1));
}

static int
rp_wait4_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *cur = rp_proc_of_thread(td);
	struct rp_proc *found;
	pid_t want = (pid_t)a->a[0];
	int options = (int)a->a[2];
	int *statusp = (int *)(uintptr_t)a->a[1];
	int i, pid;

	if (cur == &rp_procs[0])
		return (ECHILD);
	if (statusp != NULL &&
	    !rp_user_writable_ok((uintptr_t)statusp, sizeof(*statusp)))
		return (EFAULT);
	for (;;) {
		if (rp_sig_next(cur, 0) != 0)
			return (EINTR);
		found = NULL;
		for (i = 1; i < RP_MAXPROC; i++) {
			if (!rp_procs[i].used ||
			    rp_procs[i].ppid != cur->pid)
				continue;
			if (want > 0 && rp_procs[i].pid != want)
				continue;
			if (rp_procs[i].state == RP_PS_EXITED) {
				found = &rp_procs[i];
				break;
			}
		}
		if (found != NULL) {
			pid = found->pid;
			if (statusp != NULL)
				*statusp = found->exit_status;
			found->used = 0;
			td->td_retval[0] = pid;
			return (0);
		}
		if ((options & 1) != 0) {	/* WNOHANG */
			td->td_retval[0] = 0;
			return (0);
		}
		tsleep(&rp_wait_chan, PNOLOCK, "wait4", 0);
	}
}

static int
rp_read_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_writable_ok((uintptr_t)a->a[1], (size_t)a->a[2]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_read((int)a->a[0],
	    (void *)(uintptr_t)a->a[1], (size_t)a->a[2])));
}

static int
rp_write_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_range_ok((uintptr_t)a->a[1], (size_t)a->a[2]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_write((int)a->a[0],
	    (const void *)(uintptr_t)a->a[1], (size_t)a->a[2])));
}

static int
rp_open_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_open((const char *)(uintptr_t)a->a[0],
	    (int)a->a[1], (int)a->a[2])));
}

static int
rp_close_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;
	return (rp_sys_ret(rp_sys_close((int)a->a[0])));
}

static int
rp_getdirentries_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_writable_ok((uintptr_t)a->a[1], (size_t)a->a[2]))
		return (EFAULT);
	if (a->a[3] != 0 &&
	    !rp_user_writable_ok((uintptr_t)a->a[3], sizeof(int64_t)))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_getdirentries((int)a->a[0],
	    (void *)(uintptr_t)a->a[1], (size_t)a->a[2],
	    (int64_t *)(uintptr_t)a->a[3])));
}

static int
rp_lseek_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;
	return (rp_sys_ret(rp_sys_lseek((int)a->a[0],
	    (off_t)(int32_t)a->a[1], (int)a->a[2])));
}

static int
rp_fstat_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_writable_ok((uintptr_t)a->a[1], sizeof(struct stat)))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_fstat((int)a->a[0],
	    (struct stat *)(uintptr_t)a->a[1])));
}

static int
rp_fstatat_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[1]) ||
	    !rp_user_writable_ok((uintptr_t)a->a[2], sizeof(struct stat)))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_fstatat((int)a->a[0],
	    (const char *)(uintptr_t)a->a[1],
	    (struct stat *)(uintptr_t)a->a[2], (int)a->a[3])));
}

static int
rp_kill_call_sys(struct thread *td, void *uap)
{
	return (rp_kill_sys(td, uap));
}

static int
rp_mkdir_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_mkdir((const char *)(uintptr_t)a->a[0])));
}

static int
rp_unlink_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_unlink(
	    (const char *)(uintptr_t)a->a[0], 0)));
}

static int
rp_rename_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]) ||
	    !rp_user_str_ok((const char *)(uintptr_t)a->a[1]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_rename(
	    (const char *)(uintptr_t)a->a[0],
	    (const char *)(uintptr_t)a->a[1])));
}

static off_t
rp_sysarg_off64(struct rp_sys_args *a)
{
	uint64_t v = (uint64_t)(uint32_t)a->a[2] |
	    ((uint64_t)(uint32_t)a->a[3] << 32);

	return ((off_t)v);
}

static int
rp_truncate_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_truncate(
	    (const char *)(uintptr_t)a->a[0], rp_sysarg_off64(a))));
}

static int
rp_ftruncate_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	return (rp_sys_ret(rp_sys_ftruncate((int)a->a[0],
	    rp_sysarg_off64(a))));
}

static int
rp_statfs_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]) ||
	    !rp_user_writable_ok((uintptr_t)a->a[1], sizeof(struct statfs)))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_statfs(
	    (const char *)(uintptr_t)a->a[0],
	    (struct statfs *)(uintptr_t)a->a[1])));
}

static int
rp_fstatfs_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;

	if (!rp_user_writable_ok((uintptr_t)a->a[1], sizeof(struct statfs)))
		return (EFAULT);
	return (rp_sys_ret(rp_sys_fstatfs((int)a->a[0],
	    (struct statfs *)(uintptr_t)a->a[1])));
}

static int
rp_getpgrp_sys(struct thread *td, void *uap __unused)
{
	struct rp_proc *p = rp_proc_of_thread(td);

	if (p == &rp_procs[0])
		return (EINVAL);
	td->td_retval[0] = (register_t)p->pgid;
	return (0);
}

static int
rp_getpgid_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *cur = rp_proc_of_thread(td);
	struct rp_proc *p;
	pid_t pid = (pid_t)a->a[0];

	if (cur == &rp_procs[0])
		return (EINVAL);
	p = pid == 0 ? cur : rp_proc_find(pid);
	if (p == NULL)
		return (ESRCH);
	td->td_retval[0] = (register_t)p->pgid;
	return (0);
}

static int
rp_setpgid_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *cur = rp_proc_of_thread(td);
	struct rp_proc *target;
	pid_t pid = (pid_t)a->a[0];
	pid_t pgid = (pid_t)a->a[1];
	pid_t newpgid;
	int i, found;

	if (cur == &rp_procs[0])
		return (EINVAL);
	if (pgid < 0)
		return (EINVAL);
	target = pid == 0 ? cur : rp_proc_find(pid);
	if (target == NULL)
		return (ESRCH);
	if (target != cur && target->ppid != cur->pid)
		return (EPERM);
	if (target->sid != cur->sid)
		return (EPERM);
	newpgid = pgid == 0 ? target->pid : pgid;
	if (newpgid != target->pid) {
		found = 0;
		for (i = 1; i < RP_MAXPROC; i++) {
			if (rp_procs[i].used &&
			    rp_procs[i].state == RP_PS_RUNNING &&
			    rp_procs[i].sid == target->sid &&
			    rp_procs[i].pgid == newpgid) {
				found = 1;
				break;
			}
		}
		if (!found)
			return (EPERM);
	}
	target->pgid = newpgid;
	td->td_retval[0] = 0;
	return (0);
}

static int
rp_setsid_sys(struct thread *td, void *uap __unused)
{
	struct rp_proc *cur = rp_proc_of_thread(td);

	if (cur == &rp_procs[0] || cur->pgid == cur->pid)
		return (EPERM);
	cur->sid = cur->pid;
	cur->pgid = cur->pid;
	td->td_retval[0] = (register_t)cur->sid;
	return (0);
}

static int
rp_getsid_sys(struct thread *td, void *uap)
{
	struct rp_sys_args *a = uap;
	struct rp_proc *cur = rp_proc_of_thread(td);
	struct rp_proc *p;
	pid_t pid = (pid_t)a->a[0];

	if (cur == &rp_procs[0])
		return (EINVAL);
	p = pid == 0 ? cur : rp_proc_find(pid);
	if (p == NULL)
		return (ESRCH);
	td->td_retval[0] = (register_t)p->sid;
	return (0);
}

static int
rp_execve_sys(struct thread *td __unused, void *uap)
{
	struct rp_sys_args *a = uap;
	int error;

	if (!rp_user_str_ok((const char *)(uintptr_t)a->a[0]) ||
	    !rp_user_argv_ok((char *const *)(uintptr_t)a->a[1]) ||
	    !rp_user_argv_ok((char *const *)(uintptr_t)a->a[2]))
		return (EFAULT);
	error = rp_execve_flat((const char *)(uintptr_t)a->a[0],
	    (char *const *)(uintptr_t)a->a[1],
	    (char *const *)(uintptr_t)a->a[2]);
	if (error != 0)
		return (-error);
	{
		struct rp_proc *p = rp_proc_of_thread(td);
		if (p != &rp_procs[0] && p->vfork_wait) {
			p->vfork_wait = 0;
			wakeup(&rp_wait_chan);
		}
	}
	td->td_retval[0] = 0;
	return (0);
}

#define RP_SYSENT(n, fn, narg) \
	[n] = { .sy_call = (sy_call_t *)(fn), .sy_narg = (narg), \
		.sy_thrcnt = SY_THR_STATIC }
static struct sysent rp_sysent[SYS_MAXSYSCALL] = {
	RP_SYSENT(SYS_exit, rp_exit_sys, 1),
	RP_SYSENT(SYS_fork, rp_fork_sys, 0),
	RP_SYSENT(SYS_vfork, rp_vfork_sys, 0),
	RP_SYSENT(SYS_sigaction, rp_sigaction_sys, 3),
	RP_SYSENT(SYS_sigprocmask, rp_sigprocmask_sys, 3),
	RP_SYSENT(SYS_sigreturn, rp_sigreturn_sys, 1),
	RP_SYSENT(SYS_wait4, rp_wait4_sys, 4),
	RP_SYSENT(SYS_read, rp_read_sys, 3),
	RP_SYSENT(SYS_write, rp_write_sys, 3),
	RP_SYSENT(SYS_open, rp_open_sys, 3),
	RP_SYSENT(SYS_close, rp_close_sys, 1),
	RP_SYSENT(SYS_unlink, rp_unlink_sys, 1),
	RP_SYSENT(SYS_rename, rp_rename_sys, 2),
	RP_SYSENT(SYS_truncate, rp_truncate_sys, 4),
	RP_SYSENT(SYS_ftruncate, rp_ftruncate_sys, 4),
	RP_SYSENT(SYS_statfs, rp_statfs_sys, 2),
	RP_SYSENT(SYS_fstatfs, rp_fstatfs_sys, 2),
	RP_SYSENT(SYS_getpgrp, rp_getpgrp_sys, 0),
	RP_SYSENT(SYS_getpgid, rp_getpgid_sys, 1),
	RP_SYSENT(SYS_setpgid, rp_setpgid_sys, 2),
	RP_SYSENT(SYS_setsid, rp_setsid_sys, 0),
	RP_SYSENT(SYS_getsid, rp_getsid_sys, 1),
	RP_SYSENT(SYS_getpid, rp_getpid_sys, 0),
	RP_SYSENT(SYS_getuid, rp_getuid_sys, 0),
	RP_SYSENT(SYS_geteuid, rp_geteuid_sys, 0),
	RP_SYSENT(SYS_getppid, rp_getppid_sys, 0),
	RP_SYSENT(SYS_execve, rp_execve_sys, 3),
	RP_SYSENT(SYS_mkdir, rp_mkdir_sys, 1),
	RP_SYSENT(SYS_lseek, rp_lseek_sys, 3),
	RP_SYSENT(SYS_fstat, rp_fstat_sys, 2),
	RP_SYSENT(SYS_fstatat, rp_fstatat_sys, 4),
	RP_SYSENT(SYS_kill, rp_kill_call_sys, 2),
	RP_SYSENT(SYS_getdirentries, rp_getdirentries_sys, 4),
};
#undef RP_SYSENT
static char rp_sysentvec_name[] = "rpid32";
static struct sysentvec rp_sysentvec = {
	.sv_size = SYS_MAXSYSCALL,
	.sv_table = rp_sysent,
	.sv_name = rp_sysentvec_name,
};

static int
rp_nosys_sys(struct thread *td __unused, void *uap __unused)
{
	return (ENOSYS);
}

struct rp_trace_ent {
	uint32_t nr;
	int32_t error;
	int32_t ret;
};
static struct rp_trace_ent rp_trace[16];
static uint32_t rp_trace_next;

static const char *
rp_syscall_name(uint32_t nr)
{
	switch (nr) {
	case SYS_exit: return ("exit");
	case SYS_fork: return ("fork");
	case SYS_vfork: return ("vfork");
	case SYS_sigaction: return ("sigaction");
	case SYS_sigprocmask: return ("sigprocmask");
	case SYS_sigreturn: return ("sigreturn");
	case SYS_wait4: return ("wait4");
	case SYS_read: return ("read");
	case SYS_write: return ("write");
	case SYS_open: return ("open");
	case SYS_close: return ("close");
	case SYS_unlink: return ("unlink");
	case SYS_rename: return ("rename");
	case SYS_truncate: return ("truncate");
	case SYS_ftruncate: return ("ftruncate");
	case SYS_statfs: return ("statfs");
	case SYS_fstatfs: return ("fstatfs");
	case SYS_getpgrp: return ("getpgrp");
	case SYS_getpgid: return ("getpgid");
	case SYS_setpgid: return ("setpgid");
	case SYS_setsid: return ("setsid");
	case SYS_getsid: return ("getsid");
	case SYS_getpid: return ("getpid");
	case SYS_getuid: return ("getuid");
	case SYS_geteuid: return ("geteuid");
	case SYS_getppid: return ("getppid");
	case SYS_execve: return ("execve");
	case SYS_mkdir: return ("mkdir");
	case SYS_lseek: return ("lseek");
	case SYS_fstat: return ("fstat");
	case SYS_fstatat: return ("fstatat");
	case SYS_kill: return ("kill");
	case SYS_getdirentries: return ("getdirentries");
	default: return ("syscall");
	}
}

static void
rp_trace_record(uint32_t nr, int error, int ret)
{
	struct rp_trace_ent *e = &rp_trace[rp_trace_next++ %
	    (sizeof(rp_trace) / sizeof(rp_trace[0]))];
	e->nr = nr;
	e->error = error;
	e->ret = ret;
}

int
rp_vfs_trace_dump(char *out, size_t cap)
{
	size_t used = 0;
	uint32_t total = rp_trace_next;
	uint32_t count = total < 16 ? total : 16;

	if (cap == 0)
		return (0);
	out[0] = '\0';
	for (uint32_t i = 0; i < count; i++) {
		struct rp_trace_ent *e = &rp_trace[(total - count + i) %
		    (sizeof(rp_trace) / sizeof(rp_trace[0]))];
		int n = snprintf(out + used, cap - used,
		    "%s(%u) ret=%d err=%d\n", rp_syscall_name(e->nr),
		    (unsigned)e->nr, e->ret, e->error);
		if (n < 0 || (size_t)n >= cap - used)
			break;
		used += (size_t)n;
	}
	return ((int)used);
}

void
rp_svc_dispatch(uint32_t *saved, uint32_t *hw)
{
	extern void rp2350_preempt_point(void);
	uint32_t nr = saved[3];		/* user r7 */
	struct sysent *se;
	struct rp_sys_args args;
	int error;

	rp2350_preempt_point();
	curthread->td_retval[0] = 0;
	rp_svc_saved = saved;
	rp_svc_hw = hw;
	bzero(&args, sizeof(args));
	args.a[0] = hw[0];
	args.a[1] = hw[1];
	args.a[2] = hw[2];
	args.a[3] = hw[3];
	if (nr >= (uint32_t)rp_sysentvec.sv_size ||
	    rp_sysentvec.sv_table[nr].sy_call == NULL)
		error = rp_nosys_sys(curthread, &args);
	else {
		se = &rp_sysentvec.sv_table[nr];
		error = se->sy_call(curthread, &args);
	}
	if (rp_sigreturn_active) {
		uintptr_t base;
		uint32_t pad;

		rp_sigreturn_active = 0;
		pad = (rp_sigreturn_hw[7] & 0x200) != 0 ? 4 : 0;
		base = (rp_sigreturn_orig_sp - 32 - pad) & ~7u;
		for (int si = 0; si < 8; si++)
			((uint32_t *)base)[si] = rp_sigreturn_hw[si];
		rp_sig_set_psp((uint32_t)base);
		for (int si = 0; si < 8; si++)
			saved[si] = rp_sigreturn_r4[si];
		rp_svc_saved = NULL;
		rp_svc_hw = NULL;
		return;
	}
	rp_svc_saved = NULL;
	rp_svc_hw = NULL;
	rp_trace_record(nr, error, error != 0 ? 0 :
	    (int)curthread->td_retval[0]);
	if (rp_exec_pending != 0) {
		hw[6] = (uint32_t)rp_exec_pending;
		hw[0] = (uint32_t)rp_exec_argc;
		hw[1] = rp_exec_argv;
		hw[2] = rp_exec_envp;
		hw[3] = 0;
		hw[7] &= ~0x20000000u;
		rp_exec_pending = 0;
		return;
	}
	if (rp_exit_pending) {
		hw[6] = (uint32_t)(uintptr_t)rp_vfs_user_exit_stub | 1u;
		hw[0] = (uint32_t)rp_user_exit_code;
		hw[1] = 0;
		hw[7] &= ~0x20000000u;
		rp_exit_pending = 0;
		return;
	}
	if (error != 0) {
		hw[0] = (uint32_t)error;
		hw[1] = 0;
		hw[7] |= 0x20000000u;	/* PSR_C */
	} else {
		hw[0] = curthread->td_retval[0];
		hw[1] = 0;
		hw[7] &= ~0x20000000u;
	}
	rp_deliver_signal(saved, hw);
}

static void
rp_vfs_user_exit_stub(void)
{
	for (;;)
		tsleep(&rp_user_done, PNOLOCK, "uexit", 0);
}

static void
rp_vfs_user_thread(void *arg __unused)
{
	void (*entry)(void) = (void (*)(void))(RP_USER_ADDR | 1u);

	printf("rp2350: entering userland at 0x%x\n", RP_USER_ADDR);
	{
		extern void rp_user_enter(uint32_t entry, uint32_t stack_top);
		struct rp_proc *p = rp_proc_of_thread(curthread);
		uintptr_t top;

		if (p->ustack == NULL)
			panic("userland: main user stack missing");
		top = (uintptr_t)p->ustack + p->ustack_size;
		rp_mpu_enable();
		rp_mpu_set_user_stack((uintptr_t)p->ustack);
		rp_user_enter((uint32_t)(uintptr_t)entry, (uint32_t)top);
	}
	if (!rp_user_done)
		printf("rp2350: userland returned without exit\n");
	else if (rp_user_exit_code != 0)
		printf("rp2350: userland failed (exit %d)\n",
		    rp_user_exit_code);
	for (;;)
		tsleep(&rp_user_done, PNOLOCK, "user", 0);
}

static void
rp_vfs_init(void *dummy __unused)
{
	size_t len = (size_t)(rp_user_blob_end - rp_user_blob_start);

	rp_ramfs_init();
	if (len > 0x3000)
		panic("userland: userland blob too large: %lu", (u_long)len);
	memset((void *)RP_USER_ADDR, 0, 0x3000);
	memcpy((void *)RP_USER_ADDR, rp_user_blob_start, len);
	memcpy((void *)RP_SIG_RESTORER_ADDR, rp_sig_restorer,
	    sizeof(rp_sig_restorer));
	__asm __volatile("dsb\n\tisb" : : : "memory");
	printf("rp2350: loaded %lu-byte userland image\n", (u_long)len);
}
SYSINIT(rp2350_vfs_init, SI_SUB_VFS, SI_ORDER_FIRST, rp_vfs_init, NULL);

static void
rp_vfs_start(void *dummy __unused)
{
	if (kproc_kthread_add(rp_vfs_user_thread, NULL, &rp_user_proc, NULL, 0,
	    0, "init", "userland") != 0)
		panic("userland: kproc_kthread_add failed");
}
SYSINIT(rp2350_vfs_start, SI_SUB_LAST, SI_ORDER_THIRD, rp_vfs_start, NULL);

void
rp_fault_report(uint32_t *frame)
{
	static char msg[256];
	volatile uint32_t *scb = (volatile uint32_t *)0xe000ed00;
	extern int rp_usb_cdc_configured(void);
	extern void rp_usb_cdc_poll(void);
	int sent_usb;

	snprintf(msg, sizeof(msg),
	    "FAULT pc=%x lr=%x xpsr=%x cfsr=%x hfsr=%x dfsr=%x mmfar=%x bfar=%x\n"
	    "FAULT r0=%x r1=%x r2=%x r3=%x r12=%x\n",
	    frame[6], frame[5], frame[7], scb[0x28 / 4], scb[0x2c / 4],
	    scb[0x30 / 4], scb[0x34 / 4], scb[0x38 / 4],
	    frame[0], frame[1], frame[2], frame[3], frame[4]);
	cnputs(msg);
	sent_usb = rp_usb_cdc_configured();
	/* Keep the USB console alive while faulted so hardware bring-up
	 * failures are visible even without a UART adapter. */
	for (;;) {
		rp_usb_cdc_poll();
		if (!sent_usb && rp_usb_cdc_configured()) {
			cnputs(msg);
			sent_usb = 1;
		}
	}
}
