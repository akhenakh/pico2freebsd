# FreeBSD/RP2350 kernel port

This directory holds the **real FreeBSD 15.2 kernel port** for the RP2350
Cortex-M33, kept alongside the existing Pico2BSD network/SSH prototype so the
working board image remains available as a test oracle.

## Milestones

- **M1 — DONE:** real FreeBSD `sys/kern` boot path.
  - `sys/kern/init_main.c` (patched only to guard proc0/init creation for M1,
    see `patches/0001-rp2350-init-main-m1.patch`)
  - `sys/kern/subr_prf.c`, `subr_sbuf.c`, `subr_msgbuf.c`
  - `sys/libkern/{bcd,strlen,strlcpy,strncpy,strdup,strsep,strcmp,memchr,memset}.c`
  - real `SYSINIT` linker set + `mi_startup()` execution: FreeBSD copyright,
    trademark, 32-bit warning and port machine-layer SYSINIT print through
    `kprintf` over RP2350 UART0.
  - new `sys/arm/rp2350` machine layer: vector table/reset (`start.S`), UART0
    console, panic, critical-section primitives, linker script, M33 `pcpu.h`
    thread-pointer override (no CP15 on Cortex-M33), and M1 stubs for
    not-yet-ported services (`malloc`, locks, msgbuf/sbuf support, sysctl).
- **M2 — DONE:** real no-MMU VM/UMA/malloc.
  - `sys/vm/vm_phys.c`, `vm_page.c`, `vm_domainset.c`, `vm_radix.c`,
    `sys/vm/uma_core.c`, `sys/kern/kern_malloc.c`, `sys/kern/subr_pctrie.c`
    (plus `sys/libkern/strchr.c`) are built unmodified.
  - RP2350 allocation is a true `vm_page`/`vm_phys` free list over SRAM above
    the kernel image and stack; `malloc`/`free` use real FreeBSD UMA kegs and
    the M1 bump allocator is gone.
  - New port headers: `vmparam.h` (identity-mapped no-MMU), `atomic.h`
    (Cortex-M33 LDREX/STREX + IRQ-masked 64-bit), `sf_buf.h`. `m2_stubs.c`
    supplies the no-MMU identity pmap, contiguous `kmem_*` helpers, minimal
    `pcpu`/`counter(9)` and lock/sysctl/sleep placeholders until M3.
  - Boot-time self-test allocates, zero-checks, corrupt-checks and frees UMA
    buffers; output: `rp2350: FreeBSD VM: <N> pages; UMA ready` and
    `rp2350: FreeBSD UMA malloc/free selftest OK`.
- **M3 — DONE:** real FreeBSD locks, sleepqueue, callouts and ULE scheduler.
  - Imported unmodified: `kern_mutex.c`, `kern_rwlock.c`, `kern_sx.c`,
    `kern_condvar.c`, `subr_sleepqueue.c`, `subr_turnstile.c`,
    `kern_timeout.c`, `kern_synch.c`, `kern_switch.c`, `kern_idle.c`,
    `kern_context.c`, `subr_lock.c`, `sched_ule.c`, `libkern/strcpy.c`.
  - FreeBSD 15's `sched_shim.c` uses ELF IFUNC; `patches/0002-rp2350-sched-shim-no-ifunc.patch`
    replaces the IFUNC dispatchers with direct calls to the selected ULE
    instance (bare-metal ELF loader has no ifunc resolver).
  - New `m3_arch.c` supplies the Cortex-M33 timebase (RP2350 TIMER0), DPCPU
    RAM copy, cooperative context switch (`start_m3.S`), spinlock/critical
    sections, per-CPU/cpuset stubs, `cpu_idle()` callout polling, and the
    `kthread_add`/`kproc_kthread_add` APIs. `build.sh` generates `offset.inc`
    and the `device_if.h`/`bus_if.h` headers.
  - Boot self-test creates two kernel threads via `kthread_add`; one holds an
    `sx` and sleeps on a callout timeout, the other blocks contending on the
    `sx`; the timeout fires from `cpu_idle`, wakes thread 0, which releases
    the `sx` and wakes thread 1: `rp2350: M3 kthread/mutex/sx/sleepq/callout
    selftest OK`.
- **M4 — DONE:** FreeBSD vnode/VOP ramfs, syscall layer, flat Thumb userland.
  - `sys/kern/subr_uio.c` and generated `vnode_if.c` / `vnode_if.h` from
    FreeBSD 15.2 are imported, so file I/O uses real FreeBSD `uiomove()` and
    the real generated `VOP_*` dispatch.
  - New `sys/arm/rp2350/m4_vfs.c` implements a RAM filesystem using genuine
    FreeBSD `struct vnode`, `struct vop_vector`, `struct componentname`,
    `struct vattr`, `struct uio` and `struct dirent` interfaces: VOP_LOOKUP,
    CREATE, MKDIR, REMOVE, GETATTR, READ, WRITE, READDIR, OPEN/CLOSE/ACCESS.
  - A small FreeBSD-ABI syscall layer implements `exit`, `read`, `write`,
    `open`, `close`, `mkdir`, `unlink`, `getdirentries` (r7 syscall number,
    r0-r5 args, carry-on-error return convention) using an SVC handler in
    `start_m3.S` and the Cortex-M vector table in `start.S`.
  - `freebsd/userland/user.c` is built as a separate flat Thumb image linked at
    `0x20078000`, embedded in the kernel flash and copied into reserved SRAM.
    It opens/reads `/hello.txt`, creates and writes `/created.txt`, reads it
    back, calls `getdirentries("/")`, and exits: the kernel prints
    `rp2350: M4 VFS/ramfs/syscall/userland selftest OK`.
  - Full FreeBSD `vfs_subr.c`/namecache/exec plumbing is not imported yet;
    the port VFS core resolves paths directly over `VOP_LOOKUP` and executes
    the flat image in privileged thread mode (no MMU/MPU isolation).
- **M5 — DONE:** dual-core FreeBSD core 0 + Pico SDK network core 1.
  - `src/main_m5.c` / `src/m5_heap.c` add a `pico2bsd_net` CMake target: Pico
    SDK runtime on core 0 launches the existing CYW43439 + lwIP + SSH core-1
    stack (`src/wifi.c`, `src/net.c`, `src/ssh.c`, `src/netcmd.c`), then jumps
    to the FreeBSD kernel linked at flash `0x10100000` / SRAM `0x20048000`.
  - Shared SRAM mailbox addresses (`mb_shell_req`, `mb_net_req`, `net_pub`)
    are extracted from `pico2bsd_net.elf` at build time into
    `build/generated/m5_mailbox_addrs.h`; `sys/arm/rp2350/m5_net.c` runs on
    FreeBSD core 0, executes SSH shell RPC commands (`uname`, `cat`, `ls`,
    `pwd`, `echo`, ...), and forwards network commands (`ifconfig`, `wifi`,
    `dhcp`, `ping`, `fetch`) to core 1 over `mb_net_req`. No network stack is
    linked into the FreeBSD core (`CONFIG_NET` stays off).
  - `freebsd/merge_m5.py` merges the Pico SDK ELF segments and the high-flash
    FreeBSD ELF segments into `build/freebsd-m5.elf` for the simulator.
  - Memory split: Pico SDK core1 `.data`/`.bss` 0x20000000-0x20026000, its
    newlib heap bounded by a strong `_sbrk` at 0x20046000; FreeBSD kernel
    data/bss/VM starts at 0x20048000; flat userland is loaded at 0x20078000;
    FreeBSD stack is 0x2007b000-0x2007f000. Core 1's `sleep_ms` is wrapped to
    a busy wait because the Pico alarm IRQ pool belongs to core 0 (now FreeBSD).
  - `./freebsd/test_m5.sh` boots the combined image on `rp2350sim` with the
    `pico2bsd` board (CYW43439 + host TCP forward), waits for the mailbox
    service, then verifies SSH exec of `uname -a; cat /hello.txt; ls; ifconfig`
    returns FreeBSD/ramfs output and core-1 Wi-Fi/DHCP status.

## Current limitations

- No MMU/MPU: flat userland runs privileged and shares the kernel address
  space; syscall pointers are trusted.
- No full `vfs_subr.c`/`namei`/namecache, no vnode reference counting,
  no `vfork`/`execve` loader yet; the flat userland blob is loaded at boot.
- RAM filesystem is static/in-memory (8 inodes, 512 bytes per file).
- Kernel execution is cooperative on core 0: no hardware timer/PendSV
  preemption, callouts are polled from `cpu_idle()`; core 1 runs the existing
  Pico SDK polled network stack.
- M5 SSH shell supports a focused command set on core 0 plus forwarded
  network commands on core 1; it is not a full FreeBSD userland shell.
- Combined-image layout is a fixed SRAM/flash split; real-hardware picobin
  wrapping and flash programming are not done yet.

## Build and run

Requires FreeBSD 15.2 source. The build looks for it at:

1. `$FREEBSD_SRC`
2. `.cache/15.2-RELEASE/src/usr/src` (created by `scripts/fetch_freebsd.sh`)
3. `../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src` (current workspace)

```sh
./freebsd/build.sh      # -> build/freebsd-rp2350.elf (standalone M1-M4)
./freebsd/run.sh        # boot standalone on rp2350sim, UART0 console
./freebsd/test.sh       # build + assert M1-M4 selftests

./freebsd/build_m5.sh   # Pico core1 stack + FreeBSD core0 -> build/freebsd-m5.elf
./freebsd/run_m5.sh     # boot combined image with CYW43439 board
./freebsd/test_m5.sh    # build + SSH/VFS/mailbox end-to-end test
```

Expected M1 output on UART0:

```
Copyright (c) 1992-2025 The FreeBSD Project.
Copyright (c) 1979, 1980, 1983, 1986, 1988, 1989, 1991, 1992, 1993, 1994
        The Regents of the University of California. All rights reserved.
FreeBSD is a registered trademark of The FreeBSD Foundation.
FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm
clang (RP2350 bare-metal target)
WARNING: 32-bit kernels are deprecated and may be removed in FreeBSD 16.0.
rp2350: Cortex-M33 machine layer ready (M1 SYSINIT)
```

## How the kernel is put together

- Compiler: `clang --target=armv8m.main-none-eabi -mcpu=cortex-m33` (FreeBSD's
  clang-friendly headers and `int32_t` types; `arm-none-eabi-gcc`'s newlib
  `int32_t` is `long int` and conflicts with FreeBSD's `_types.h`).
- Linker: `ld.lld` with `sys/arm/rp2350/linker.ld`, XIP flash at
  `0x10000000` (standalone) or `0x10100000` (M5), SRAM at `0x20048000`,
  16 KiB stack at top. Loader uses ELF physical addresses, so `.data` is
  linked with physical = virtual SRAM address.
  Link the Cortex-M33 `thumb/v8-m.main/nofp/libgcc.a` multilib, not the
  default ARM-state archive (which faults on M33).
- Headers: a build-time `machine/` overlay symlinks all of
  `sys/arm/include/*`, replacing only the files the Cortex-M33 port owns
  (currently `pcpu.h`). `freebsd/include/stdint.h` redirects kernel
  `<stdint.h>` to FreeBSD's `<sys/stdint.h>`, and `freebsd/include/opt/*.h`
  are the minimal kernel option headers.
- The M1 patch guards `proc0_init`, `proc0_post`, `start_init`, `create_init`
  and `kick_init` with `RP2350_M1_NO_PROC0`; the port bootstraps `proc0` and
  `thread0` and creates kernel threads through its own `kthread_add`/`kproc_kthread_add`
  implementation.

## Stubs still in use

- `m1_stubs.c`/`m2_stubs.c` retain minimal sysctl/msgbuf/copyin/uiomove-adjacent
  helpers and `sched_*`/pcpu glue; VM/UMA/malloc and locks/sleepqueues are real
  FreeBSD code from M2/M3.
- Process/credential/fork/exec and most BSD syscalls are not ported yet; the
  M4 syscall layer is a focused subset for the flat userland.
- Interrupts/MPU are not used by the FreeBSD core; exceptions are limited to
  SVCall for syscalls plus fault diagnostics.
- ELF is loaded directly by rp2350sim; real-hardware picobin/boot2 wrapping is
  not done yet.
