# FreeBSD/RP2350 kernel port

> **Experimental / teaching port.** This directory contains a research and
> teaching port of FreeBSD 15.2 to the Raspberry Pi RP2350 (Cortex-M33). It is
> not a supported FreeBSD architecture and is not suitable for production.
> The goal is to run genuine FreeBSD kernel subsystems on a small bare-metal
> target and to document exactly which pieces are unmodified FreeBSD, port
> glue, or simplified teaching implementations.

This directory holds the **real FreeBSD 15.2 kernel port** for the RP2350
Cortex-M33. The built image is the project's primary firmware for Pico 2 W and
Waveshare RP2350B-Plus-W.

## Implemented subsystems

### Boot, console and kernel core

- `sys/kern/init_main.c` is compiled from FreeBSD 15.2 with one small patch
  (`patches/0001-rp2350-init-main-no-proc0.patch`) guarding proc0/init creation
  with `RP2350_INIT_NO_PROC0`; other boot sources are unmodified FreeBSD
  `subr_prf.c`, `subr_sbuf.c`, `subr_msgbuf.c`, and `libkern/*`.
- Real `SYSINIT` linker sets and `mi_startup()` execute the FreeBSD copyright,
  trademark, 32-bit warning and machine SYSINITs over RP2350 UART0 via
  `kprintf`.
- `start.S` provides the Cortex-M33 vector table and reset path, `machdep.c`
  the UART0 console, panic, dmesg ring and machine SYSINIT, and `start.S`/
  `include/*` the no-MMU `pcpu.h`/`atomic.h`/`vmparam.h`/`sf_buf.h` port
  headers. `kernel_stubs.c` supplies the remaining small kernel service stubs.

### VM, UMA and allocator

- FreeBSD `vm_phys.c`, `vm_page.c`, `vm_domainset.c`, `vm_radix.c`,
  `vm/uma_core.c`, `kern_malloc.c`, `subr_pctrie.c` and `libkern/strchr.c` are
  built unmodified. Allocation runs on a real `vm_page`/`vm_phys` free list
  over SRAM above the kernel image and stack; `malloc`/`free` use UMA kegs.
- `vm_stubs.c` supplies the no-MMU identity pmap, contiguous `kmem_*` helpers,
  minimal `pcpu`/`counter(9)` and early lock/sysctl/sleep placeholders plus
  built-in RP2350 tunables.
- Boot self-tests zero-check, corrupt-check and free UMA buffers:
  `rp2350: VM: <N> pages; UMA ready` and
  `rp2350: UMA malloc/free self-test passed`.

### Locks, scheduler and time

- Imported unmodified: `kern_mutex.c`, `kern_rwlock.c`, `kern_sx.c`,
  `kern_condvar.c`, `subr_sleepqueue.c`, `subr_turnstile.c`, `kern_timeout.c`,
  `kern_synch.c`, `kern_switch.c`, `kern_idle.c`, `kern_context.c`,
  `subr_lock.c`, `sched_ule.c`, `libkern/strcpy.c`.
- `patches/0002-rp2350-sched-shim-no-ifunc.patch` replaces FreeBSD 15's
  `sched_shim.c` IFUNC dispatchers with direct calls to the selected ULE
  instance (the bare-metal ELF loader has no ifunc resolver).
- `sched.c` supplies the Cortex-M33 timebase (RP2350 TIMER0), DPCPU RAM copy,
  critical sections, per-CPU/cpuset stubs, `cpu_idle()` callout polling,
  `kthread_add`/`kproc_kthread_add`, SysTick 100 Hz clock accounting and
  PendSV user-preemption hook. `context.S` holds `rp2350_switch`/`rp2350_throw`
  and the SVC/SysTick/PendSV vector stubs. `build.sh` generates `offset.inc`
  and the `device_if.h`/`bus_if.h` headers.
- A boot self-test creates two kernel threads that contend on an `sx` and wake
  through a callout timeout, logging `locking/sleepqueue/callout self-test passed`.

### VFS, syscalls and userland

- `subr_uio.c` and generated `vnode_if.c`/`vnode_if.h` come from FreeBSD 15.2,
  so file I/O uses real `uiomove()` and generated `VOP_*` dispatch.
- `vfs.c` implements an in-memory ramfs over genuine FreeBSD `vnode`,
  `vop_vector`, `componentname`, `vattr`, `uio` and `dirent` interfaces
  (`VOP_LOOKUP`, CREATE, MKDIR, REMOVE, GETATTR, READ, WRITE, READDIR,
  OPEN/CLOSE/ACCESS), a 16-entry VFS name cache and `/dev/{null,zero,console}`
  character vnodes. The ramfs holds 18 inodes with 1 KiB files.
- The SVC dispatcher calls a focused FreeBSD `struct sysent`/`sysentvec` table
  (`exit`, `fork`, `vfork`, `wait4`, `read`, `write`, `open`, `close`,
  `unlink`, `lseek`, `fstat`, `fstatat`, `getpid`, `getuid`, `geteuid`,
  `getppid`, `execve`, `mkdir`, `getdirentries`, `kill`, `sigaction`,
  `sigprocmask`, `sigreturn`) with carry-on-error return convention.
- `/bin/hello` is a real ELF32 EM_ARM `PT_LOAD` executable loaded by
  `rp_elf_load()`; `execve` copies `argv`/`envp` into the user arg area.
  `fork` allocates FreeBSD proc/thread state, copies the parent user stack and
  resumes the child through a synthetic exception frame; `wait4`, `vfork`,
  per-process fd tables, user signal frames/`sigreturn`, and copied stack
  semantics are implemented.
- `freebsd/userland/user.c`, `user_syscall.S`, `user.ld` build a flat Thumb
  image linked at `0x20078000`, embedded in the kernel flash and copied into
  reserved SRAM. It exercises VFS, `/dev`, `fork`/`wait4`, signals, `vfork`,
  `execve` and copyin validation, ending with
  `rp2350: VFS/ramfs/syscall/userland self-test passed`.
- Userland runs unprivileged (`CONTROL.nPRIV=1`) on a dedicated PSP stack.
  Cortex-M33 PMSAv8 MPU regions map only the shared user code/arg pages, the
  current process's 2 KiB stack and the user-entry trampoline; the SVC handler
  reads hardware frames from PSP and validates user pointers (`EFAULT`).
  SysTick pends PendSV, which saves the interrupted PSP frame and yields
  through ULE for timer preemption of userland threads. Kernel threads still
  switch cooperatively at safe points.

### Loopback networking

- The standalone loopback image (`RP2350_NET_LOOPBACK=1 ./freebsd/build.sh` ->
  `build/freebsd-rp2350-loopback.elf`) runs a real FreeBSD
  `mbuf`/socket/`netinet` stack on core 0 in the full SRAM aperture.
- Imported and compiled mostly unmodified from FreeBSD 15.2:
  `kern/{uipc_mbuf,uipc_mbuf2,uipc_sockbuf,uipc_socket,uipc_domain,kern_mbuf,subr_epoch,subr_hash,subr_unit}.c`,
  `libkern/{jenkins_hash,strcat,strnlen,inet_ntoa}.c`,
  `crypto/siphash/siphash.c`, `contrib/ck/src/ck_epoch.c`, and the `netinet/`
  TCP/UDP/IPv4 sources (`in`, `in_proto`, `in_pcb`, `in_rmx`, `ip_input`,
  `ip_output`, `ip_icmp`, `ip_id`, `ip_options`, `ip_reass`, `raw_ip`,
  `tcp_*`, `udp_usrreq`, `in_mcast`, `igmp`, `cc/*`). `opt_inet.h` enables
  `INET`; CK builds with `CK_USE_CC_BUILTINS=1` for Cortex-M33 `dmb`/`ldrex`.
- `net.c` supplies the minimal dataplane edge: a static `lo0` ifnet/in_ifaddr,
  one `fib4_lookup()` nexthop for `127/8`, minimal `if_*`/`ifa_*` helpers,
  portable internet checksums, kernel credentials, a deferred `netisr_queue()`
  RX ring drained from `cpu_idle`, and a TCP/UDP loopback kthread self-test.
  `net_stubs.c` covers optional hooks not needed by the path (kqueue/select,
  AIO/sendfile, jail, link-layer tables, taskqueues, sysctl, wall-clock).
- Boot output: `lo0: up...`, `TCP loopback self-test passed`,
  `UDP loopback self-test passed`, `mbuf/socket/netinet loopback self-test passed`.

### Raw CYW43439 Ethernet and `et0`

- The Pico SDK target `pico2bsd_netraw` (`src/main.c`, `src/rawbridge.c`,
  `src/rawbridge_abi.h`) links `pico_cyw43_arch_poll` with `CYW43_LWIP=0`:
  core 1 contains only the CYW43439 driver/async context (no lwIP, mbedTLS or
  SSH). Core 1 joins Wi-Fi, sends raw frames with `cyw43_send_ethernet()`,
  receives them in `cyw43_cb_process_ethernet()`, and exposes a 4-slot TX/RX
  shared-SRAM ring (`struct rb_shared`, address extracted into
  `build/generated/rawbridge_addrs.h` as `RP_RAWBRIDGE_ADDR`).
- `ethernet.c` adds a minimal `et0` Ethernet ifnet (MAC from CYW43439,
  bootstrap `10.0.2.15/24`), an ARP cache/responder, on-link/default-gateway
  `fib4_lookup()` nexthops and a deferred RX poll combined with the loopback
  netisr drain. The boot selftest resolves `10.0.2.2` over ARP and sends a
  48-byte NTP UDP request through the real FreeBSD `udp_send`/`ip_output`/mbuf
  stack, verifying the echoed reply.
- `dhcp.c` opens a FreeBSD UDP socket bound to port 68, sends
  DHCPDISCOVER/DHCPREQUEST via broadcast, parses OFFER/ACK options (address,
  mask, router, DNS, lease, server id), and rewrites the `et0` ifaddr,
  broadcast, hash bucket and default-gateway nexthop via
  `rp_eth_configure()`. `ifconfig` reports address/mask/broadcast/gateway/
  DNS/DHCP state.
- Memory layout: raw core 1 ends at SRAM `0x200062a8` and is bounded by
  `HEAP_LIMIT=0x20008000`; the FreeBSD combined kernel starts at `0x20008000`
  (`0x77000` aperture), userland loads at `0x20078000`, stack is
  `0x2007b000-0x2007f000`. The kthread pool has 8 slots with 4 KiB stacks.
- Full FreeBSD `if_ethersubr`/`netinet/if_ether`/LLTABLE/route remain replaced
  by the minimal `ethernet.c` edge.

### Kernel SSH-2 and flash keys

- `sshd.c` implements the SSH-2 server inside the FreeBSD kernel on core 0
  using the FreeBSD socket API (`socreate`/`sobind`/`solisten`/
  `solisten_dequeue`/`sosend`/`soreceive`): Curve25519-SHA256, RSA-2048 host
  key, AES-128-CTR, HMAC-SHA2-256, password auth, session/pty/exec/shell
  channels, and a local ramfs/observability shell (`uname`, `cat`, `ls`, `pwd`,
  `echo`, `whoami`, `ifconfig`, `ps`, `vmstat`, `sysctl`, `route`, `arp`,
  `netstat`, `ntp`, `verbose`, `dmesg`, `trace`, `labs`). It listens on
  `10.0.2.15:22`.
- mbedTLS is compiled into the kernel with allocator/platform hooks
  (`rp2350_mbedtls_config.h`, `freebsd/include/mbedtls-compat/`), AES ROM
  tables and reduced context/buffer sizes. Network tunables are sized for the
  520 KiB SRAM through built-in defaults; the imported sleep-queue table is
  shrunk to 32 chains.
- `ssh_auth.c` seeds `/etc/authorized_keys` from
  `freebsd/include/authorized_key.h`, sends RFC 8308 `server-sig-algs` via
  `SSH_MSG_EXT_INFO`, handles `publickey` probe/PK_OK, and verifies
  `rsa-sha2-256`/`rsa-sha2-512`/`ssh-rsa` signatures with mbedTLS. Password
  auth remains enabled. The demo fixture is `scripts/ssh_test_key`.
- `rp_flash.c` implements a flash-backed key store via the RP2350 boot ROM
  `flash_op` service in two reserved 4 KiB sectors (`0x3fe000`/`0x3ff000`).
  `/etc/authorized_keys` and the SSH host key DER persist across boots
  (`-flash` verifies writes=7 first boot, writes=0 reload). The host key is
  still the demo key from `src/ssh_host_key.h` on first boot.

### Teaching and observability

- `scripts/build_uf2.sh` (`task uf2`) wraps the final merged ELF as an RP2350
  UF2 via `picotool`.
- The kernel shell exposes `ps`, `vmstat`, `sysctl`, `route`, `arp`, `netstat`,
  `ntp`, `verbose`, `dmesg`, `trace` and `labs`; `dmesg` reads the console
  ring, `trace` shows recent syscalls, and `ntp` runs an on-demand UDP NTP
  query. The source map and lab exercises are in `freebsd/TEACHING.md`.

## Current limitations

- No MMU: userland runs unprivileged under PSP/MPU with per-stack isolation
  and kernel-pointer validation, but all processes share one flat address
  space; `fork` copies the active user stack and `vfork` emulates parent
  blocking. Unprivileged userland threads are timer-preempted via
  SysTick/PendSV; kernel threads still switch cooperatively at safe points.
- No full `vfs_subr.c`/`namei`; the port uses a small VFS name cache over
  `VOP_LOOKUP`. Ramfs is in-memory (18 inodes, 1 KiB per file); `/etc/authorized_keys`
  and the SSH host key persist in two reserved flash sectors.
- The SSH host key is still the demo RSA key in `src/ssh_host_key.h` on first
  boot; it and `/etc/authorized_keys` are loaded from flash on later boots.
  Per-device key generation and a user-facing provisioning tool remain future
  work.
- The FreeBSD network stack is a real mbuf/socket/netinet stack over a minimal
  port Ethernet/ARP/route edge, not full FreeBSD `sys/net/if.c`,
  `if_ethersubr`, `netinet/if_ether`, LLTABLE or route code. IPv4 is
  configured by the DHCP client from `dhcp.c` (bootstrap address is rewritten
  from the lease); on-link and default-gateway nexthops remain minimal port
  glue.
- Real-hardware USB CDC console on the FreeBSD core is not implemented; the
  simulator loads the ELF directly and `task uf2` wraps the merged ELF with
  `picotool`.

## Build and run

Requires FreeBSD 15.2 source. The build looks for it at:

1. `$FREEBSD_SRC`
2. `.cache/15.2-RELEASE/src/usr/src` (created by `scripts/fetch_freebsd.sh`)
3. `../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src` (current workspace)

```sh
./freebsd/build.sh           # standalone base kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh             # boot standalone on rp2350sim, UART0 console
./freebsd/test.sh            # build + assert base boot/VM/scheduler/VFS selftests

RP2350_NET_LOOPBACK=1 ./freebsd/build.sh  # loopback stack -> build/freebsd-rp2350-loopback.elf
./freebsd/run_loopback.sh     # boot loopback image on rp2350sim
./freebsd/test_loopback.sh    # build + assert loopback TCP/UDP selftest

./freebsd/build_ethernet.sh   # raw CYW43439 core 1 + FreeBSD core 0 -> build/freebsd-ethernet.elf
./freebsd/run_ethernet.sh     # boot Ethernet image with CYW43439 board
./freebsd/test_ethernet.sh    # build + assert raw-Ethernet DHCP + ARP + UDP/NTP selftest

./freebsd/build_ssh.sh        # raw CYW43439 core 1 + FreeBSD core 0 SSH -> build/freebsd-ssh.elf
./freebsd/run_ssh.sh          # boot SSH image with CYW43439 board (SSH on 10.0.2.15:22)
./freebsd/test_ssh.sh         # build + assert kernel SSH/VFS/et0 end-to-end

./freebsd/build_final.sh      # final image -> build/freebsd.elf
./freebsd/run_final.sh        # boot final image with CYW43439 board
./freebsd/test_final.sh       # build + assert final SSH/VFS/DHCP/key-auth/et0 test
```

Top-level `./build.sh`, `./run.sh`, and `task build/run/test/ui` use this
final image.

### Waveshare RP2350B-Plus-W

A second board target uses the same FreeBSD kernel with an RP2350B (QFN80,
16 MB flash) and CYW43439 on GP36–GP39:

```sh
./freebsd/build_plusw.sh   # build/freebsd-waveshare_rp2350b_plus_w.elf (+ pico2bsd alias)
./freebsd/run_plusw.sh     # boot on rp2350sim with plusw board description
./freebsd/test_plusw.sh    # full SSH/DHCP/VFS test on plusw
task plusw:build/run/test
```

The Pico SDK board header is `boards/waveshare_rp2350b_plus_w.h`; the
rp2350sim board definition is `boards/waveshare_rp2350b_plus_w.yaml`. Flash
layout/FreeBSD SRAM split are unchanged; the larger 16 MB flash leaves the
key-store sectors and firmware headroom untouched.  A WebAssembly build of the rp2350sim UI with this final
firmware is published from `dist/` via GitHub Pages (`task dist:build` /
`task dist:serve`; workflow `.github/workflows/pages.yml`).

Expected standalone boot output on UART0:

```
Copyright (c) 1992-2025 The FreeBSD Project.
Copyright (c) 1979, 1980, 1983, 1986, 1988, 1989, 1991, 1992, 1993, 1994
        The Regents of the University of California. All rights reserved.
FreeBSD is a registered trademark of The FreeBSD Foundation.
FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm
clang (RP2350 bare-metal target)
WARNING: 32-bit kernels are deprecated and may be removed in FreeBSD 16.0.
rp2350: Cortex-M33 machine dependent initialization complete
```

## How the kernel is put together

- Compiler: `clang --target=armv8m.main-none-eabi -mcpu=cortex-m33` (FreeBSD's
  clang-friendly headers and `int32_t` types; `arm-none-eabi-gcc`'s newlib
  `int32_t` is `long int` and conflicts with FreeBSD's `_types.h`).
- Linker: `ld.lld` with `sys/arm/rp2350/linker.ld`, XIP flash at
  `0x10000000` (standalone base/loopback) or `0x10100000` (combined
  ethernet/SSH/final), SRAM at `0x20048000` for the standalone base kernel,
  `0x20000000` (length `0x7f000`) for the standalone loopback image, or
  `0x20008000` (length `0x77000`, after raw CYW43439 core 1) for combined
  images, with a 16 KiB stack at top. Loader uses ELF physical addresses, so
  `.data` is linked with physical = virtual SRAM address.
  Link the Cortex-M33 `thumb/v8-m.main/nofp/libgcc.a` multilib, not the
  default ARM-state archive (which faults on M33).
- Headers: a build-time `machine/` overlay symlinks all of
  `sys/arm/include/*`, replacing only the files the Cortex-M33 port owns
  (currently `pcpu.h`). `freebsd/include/stdint.h` redirects kernel
  `<stdint.h>` to FreeBSD's `<sys/stdint.h>`, and `freebsd/include/opt/*.h`
  are the minimal kernel option headers.
- `patches/0001-rp2350-init-main-no-proc0.patch` guards `proc0_init`,
  `proc0_post`, `start_init`, `create_init` and `kick_init` with
  `RP2350_INIT_NO_PROC0`; the port bootstraps `proc0` and `thread0` and creates
  kernel threads through its own `kthread_add`/`kproc_kthread_add`
  implementation.

## Stubs still in use

- `kernel_stubs.c`/`vm_stubs.c` retain minimal sysctl/msgbuf/copyin/
  uiomove-adjacent helpers, `sched_*`/pcpu glue and built-in tunables; VM/UMA/
  malloc and locks/sleepqueues are real FreeBSD code.
- The syscall layer is a focused `sysent` subset with ELF32 exec, fork/wait4,
  signals, vfork and per-process fds for single-address-space userland. See
  `freebsd/TEACHING.md` for the source map.
- The FreeBSD core uses SVCall for syscalls, SysTick/PendSV for timer ticks and
  user preemption, and the Cortex-M33 MPU for unprivileged userland stack
  isolation; there is no MMU.
- ELF is loaded directly by rp2350sim; UF2 packaging is available through
  `scripts/build_uf2.sh` (`task uf2`).
