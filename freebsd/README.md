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
- **M2 — planned:** no-MMU `pmap` + FreeBSD `vm_page`/`vm_phys` + UMA/malloc
  arena (replaces the M1 bump allocator and stubs).
- **M3 — planned:** FreeBSD `kthread`, scheduler, callouts, mutex/sx/rwlock.
- **M4 — planned:** FreeBSD VFS + ramfs (vnops/namei), syscall table,
  `vfork`/`exec` flat in-place binaries, minimal FreeBSD-syscall userland.
- **M5 — planned:** keep CYW43439 + lwIP + SSH on core 1 (Pico SDK boot/net
  stage), connect kernel through mailbox/device; CONFIG_NET stays off.

## Build and run

Requires FreeBSD 15.2 source. The build looks for it at:

1. `$FREEBSD_SRC`
2. `.cache/15.2-RELEASE/src/usr/src` (created by `scripts/fetch_freebsd.sh`)
3. `../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src` (current workspace)

```sh
./freebsd/build.sh      # -> build/freebsd-rp2350.elf
./freebsd/run.sh        # boot on rp2350sim, UART0 console
./freebsd/test.sh       # build + assert M1 boot output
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
- Linker: `ld.lld` with `sys/arm/rp2350/linker.ld`, XIP flash at `0x10000000`,
  SRAM at `0x20000000`, 16 KiB stack at top. Loader uses ELF physical
  addresses, so `.data` is linked with physical = virtual SRAM address.
- Headers: a build-time `machine/` overlay symlinks all of
  `sys/arm/include/*`, replacing only the files the Cortex-M33 port owns
  (currently `pcpu.h`). `freebsd/include/stdint.h` redirects kernel
  `<stdint.h>` to FreeBSD's `<sys/stdint.h>`, and `freebsd/include/opt/*.h`
  are the minimal kernel option headers.
- The M1 patch guards `proc0_init`, `proc0_post`, `start_init`, `create_init`
  and `kick_init` with `RP2350_M1_NO_PROC0`; M2/M3 will restore process
  creation once VM and kernel threads exist.

## M1 limitations / stubs

Everything in `m1_stubs.c` is temporary and marked for replacement:

- bump `malloc`/`free`, no UMA/vm
- no-op mutex/sx/copyin/uiomove/msgbuf support for `subr_prf`/`subr_sbuf`
- no process table/scheduler, no VM/mmap, no filesystem/syscalls
- no interrupts or MPU yet; UART0 polling console
- `init_main.c` process-init SYSINITs are compiled out
- ELF is loaded directly by rp2350sim; real-hardware picobin/boot2 wrapping is
  part of the M5 bootstrap work.
