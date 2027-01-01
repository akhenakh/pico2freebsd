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
  trademark, 32-bit warning and machine SYSINITs via `kprintf`.
- `start.S` provides the Cortex-M33 vector table and reset path (copying the
  flash-loaded `.data` image into SRAM and zeroing `.bss`),
  `machdep.c` the UART0 console, panic, dmesg ring and machine SYSINIT,
  `usb_cdc.c` an RP2350 USB device controller CDC ACM console (USBCTRL IRQ with polled fallback) (EP0
  enumeration descriptors, standard/CDC class requests, EP2 bulk IN/OUT),
  `trng.c` the RP2350 hardware TRNG helper, and `include/*` the no-MMU
  `pcpu.h`/`atomic.h`/`vmparam.h`/`sf_buf.h` port headers. `kernel_stubs.c`
  supplies the remaining small kernel service stubs.
- Console output uses UART0 until the USB host enumerates the CDC ACM device,
  then switches to USB CDC without duplicating bytes; both UART0 and USB input
  feed the same console receive ring. Boot `.data` is stored in flash at its
  VMA/LMA pair (`__data_load_start`), so the merged image boots from both the
  simulator ELF loader and a standalone RP2350 UF2.
- `shell.c` (`shell.h`) is the shared command engine used by both `sshd.c`
  and the console shell; it executes `;`-separated commands with per-caller
  `struct rp_shell_ctx` scratch buffers (kept off the 4 KiB kthread stacks).
  `console_shell.c` runs the `console` kthread at `SI_SUB_LAST` in
  `RP2350_NET_ETHERNET` images: it polls the shared UART0/USB RX ring, echoes
  input, supports backspace/Ctrl-C/CR/LF, prints `pico2bsd# ` and writes
  command output through `cnputs()` with LF-to-CRLF translation. `exit` and
  `logout` keep the console shell active. The idle loop polls the console
  ring, so input is not lost while the shell sleeps on a short timeout.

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
  `unlink`, `rename`, `truncate`, `ftruncate`, `statfs`, `fstatfs`, `lseek`,
  `fstat`, `fstatat`, `getpid`, `getuid`, `geteuid`, `getppid`, `getpgrp`,
  `setpgid`, `getpgid`, `setsid`, `getsid`, `execve`, `mkdir`,
  `getdirentries`, `kill` (including negative-pid groups), `sigaction`,
  `sigprocmask`, `sigreturn`) with carry-on-error return convention.
  `vfs.c` implements `VOP_RENAME`, `VOP_SETATTR` truncation and `struct statfs`
  reporting over the ramfs inodes.
- `/bin/hello` is a real ELF32 EM_ARM `PT_LOAD` executable loaded by
  `rp_elf_load()`; `execve` copies `argv`/`envp` into the user arg area.
  `fork` allocates FreeBSD proc/thread state, copies the parent user stack and
  resumes the child through a synthetic exception frame; `wait4`, `vfork`,
  per-process fd tables, user signal frames/`sigreturn`, and copied stack
  semantics are implemented.
- `freebsd/userland/user.c`, `user_syscall.S`, `user.ld` build a flat Thumb
  image linked at `0x20078000`, embedded in the kernel flash and copied into
  reserved SRAM. It exercises VFS, rename/truncate/ftruncate/statfs, process
  groups/sessions, `/dev`, `fork`/`wait4`, signals, `vfork`, `execve` and
  copyin validation, ending with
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
- `net.c` supplies the remaining dataplane edge: `lo0` ifnet/in_ifaddr,
  minimal `if_*`/`ifa_*` helpers, portable internet checksums, kernel
  credentials, a deferred `netisr_queue()` RX ring drained from `cpu_idle`, and
  a TCP/UDP loopback kthread self-test. `net_stubs.c` covers optional hooks not
  needed by the path (kqueue/select, AIO/sendfile, jail, taskqueues, sysctl,
  wall-clock). TCP socket buffers are tuned for the RP2350 SRAM budget
  (`sb_max` 64 KiB, `tcp_sendspace` 16 KiB, `tcp_recvspace` 32 KiB).
- The loopback selftest also runs a 4 KiB stream over 1500-byte MTU loopback
  segments and a deterministic one-packet drop test that waits for the real
  FreeBSD TCP retransmission timer to recover and verifies `tcps_sndrexmitpack`
  advanced.
- Boot output: `lo0: up...`, `TCP loopback self-test passed`,
  `TCP retransmit/stress self-test passed`, `UDP loopback self-test passed`,
  `mbuf/socket/netinet loopback self-test passed`.

### Raw CYW43439 Ethernet and `et0`

- The Pico SDK target `pico2bsd_netraw` (`src/main.c`, `src/rawbridge.c`,
  `src/rawbridge_abi.h`) links `pico_cyw43_arch_poll` with `CYW43_LWIP=0`:
  core 1 contains only the CYW43439 driver/async context (no lwIP, mbedTLS or
  SSH). Core 1 joins Wi-Fi, sends raw frames with `cyw43_send_ethernet()`,
  receives them in `cyw43_cb_process_ethernet()`, and exposes a 4-slot TX/RX
  shared-SRAM ring (`struct rb_shared`, address extracted into
  `build/generated/rawbridge_addrs.h` as `RP_RAWBRIDGE_ADDR`). The CYW43439 is
  2.4 GHz-only: use a matching 2.4 GHz WPA2 (or open) AP. `WIFI_SSID`/
  `WIFI_PASS` environment variables passed to `build_final.sh`,
  `build_ethernet.sh`, `build_ssh.sh` or `build_plusw.sh` update the CMake
  cache even when it already exists; the default `Test Network`/`secret123`
  matches the simulator's virtual AP.
- `cyw43_wifi_link_status()` reports `CYW43_LINK_JOIN` as soon as the join
  request is accepted, so `cyw43_tcpip_link_status()` treats the rawbridge
  link-up callback (`rb_shared.link_up`) as the only association-up signal.
  Core 1 waits up to 8 s for the initial association before handing off core 0,
  then keeps polling and retries the join (1 s backoff, 10 s join timeout) so
  an AP that comes up later still works. After handoff `cyw43_delay_ms/us` are
  wrapped to busy waits because the SDK's default alarm pool belongs to core 0
  (now FreeBSD); the rawbridge status fields (`wifi_init_rc`, `wifi_join_rc`,
  `wifi_status`, `ssid`) are reported by the `et0` selftest on link failure.
- `ethernet.c` is now the driver edge only: it registers `et0` via FreeBSD
  `ether_ifattach()`, hands RX frames to `ether_input()`, connects
  `if_transmit` to the raw CYW43439 bridge rings, waits on real LLTABLE ARP
  resolution for boot traffic, and exposes stats/accessors to the shell.
- The real FreeBSD Ethernet/ARP/route stack is compiled from unmodified 15.2
  sources: `net/if_llatbl.c`, `net/if_ethersubr.c`, `netinet/if_ether.c`,
  `net/radix.c`, `net/route.c`, the standard `net/route/*.c` files
  (`nhop`, `nhop_ctl`, `nhop_utils`, `route_ctl`, `route_helpers`,
  `route_ifaddrs`, `route_rtentry`, `route_subscription`, `route_tables`,
  `route_temporal`), `netinet/in_fib.c`, `kern/kern_rmlock.c` and
  `libkern/inet_ntop.c`. `net.c` installs prefix/gateway routes through
  `rib_add_route()`/`rib_del_route_px()` and dumps routes with `rib_walk()`;
  ARP entries live in the LLTABLE. `net/if.c` (`if_attach`, `ifaddr`
  management) remains minimal port glue.
- `dhcp.c` opens a FreeBSD UDP socket bound to port 68, sends
  DHCPDISCOVER/DHCPREQUEST via broadcast, parses OFFER/ACK options (address,
  mask, router, DNS, lease, server id), and rewrites the `et0` ifaddr,
  broadcast, hash bucket and default-gateway route via `rp_eth_configure()`.
  `ifconfig` reports address/mask/broadcast/gateway/DNS/DHCP state, and
  `ifconfig -a`/`ifconfig lo0` include the loopback interface.
- `dns.c` resolves A records through a real FreeBSD UDP socket to the
  DHCP-provided resolver (`dns NAME` shell command), and the shell route
  command supports adding/deleting CIDR/default gateway routes through the
  real RIB.
- Memory layout: raw core 1 ends at SRAM `0x200062a8` and is bounded by
  `HEAP_LIMIT=0x20008000`; the FreeBSD combined kernel starts at `0x20008000`
  (`0x77000` aperture), userland loads at `0x20078000`, stack is
  `0x2007b000-0x2007f000`. The kthread pool has 4 KiB stacks and 9 slots in
  standalone/loopback builds or 10 slots in `RP2350_NET_ETHERNET` builds (the
  extra slot runs the `console` shell kthread).

### Kernel SSH-2 and flash keys

- `sshd.c` implements the SSH-2 server inside the FreeBSD kernel on core 0
  using the FreeBSD socket API (`socreate`/`sobind`/`solisten`/
  `solisten_dequeue`/`sosend`/`soreceive`): Curve25519-SHA256, per-device
  ECDSA P-256 host key (or a provisioned RSA host key), AES-128-CTR,
  HMAC-SHA2-256, password auth, session/pty/exec/shell channels, and the
  shared ramfs/observability shell engine `shell.c` (`uname`, `cat`, `ls`,
  `mv`, `df`, `pwd`, `echo`, `whoami`, `ifconfig`, `ps`, `vmstat`, `sysctl`,
  `route [add|del]`, `arp`, `netstat`, `ntp`, `dns`, `usb`, `verbose`,
  `dmesg`, `trace`, `labs`). It listens on port 22 of the DHCP-assigned `et0`
  address (the simulator leases `10.0.2.15`, real LANs get their own lease).
- `console_shell.c` exposes the same command engine interactively on
  `/dev/console` (prompt `pico2bsd# `) over USB CDC or UART0 input; it is
  included in Ethernet/SSH builds alongside `shell.c`.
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
  Hardware requires the runtime-address flag/address (`0x10...`), ownership
  of boot lock `BOOTROM_LOCK_FLASH_OP` (`BOOTRAM+0x810`, else
  `BOOTROM_ERROR_LOCK_REQUIRED`), and interrupts masked during the ROM call.
  Before a flash op core 0 asks core 1 through `rb_shared.flash_req/flash_ack`
  to park in an SRAM-resident loop, because XIP is unavailable while flash is
  erased/programmed and both cores otherwise execute from flash. On first boot
  with an empty host-key slot, `sshd.c` generates an ECDSA P-256 key with
  `mbedtls_ecp_gen_key()` using RP2350 TRNG entropy (`trng.c`) and saves its
  DER in slot 1; later boots reuse it with no flash write.
  `/etc/authorized_keys` is loaded from slot 0 if provisioned, otherwise the
  demo RSA fixture seeds it. `scripts/provision_keys.py` creates/updates raw
  4 MiB/16 MiB flash images with `--authorized-key`, `--host-key` (RSA or
  ECDSA DER) and `--clear-host-key`.

### Teaching and observability

- `scripts/build_uf2.sh` (`task uf2`) wraps the final merged ELF flash
  segments (including the `.data` load image) as an RP2350 UF2 via `picotool`;
  `scripts/test_freebsd_flash.py` validates provisioned key auth and host-key
  persistence across reboots with `-flash`.
- The kernel shell exposes `ps`, `vmstat`, `sysctl`, `route [add|del]`, `arp`,
  `netstat`, `ntp`, `dns NAME`, `usb`, `mv`, `df`/`statfs`, `ifconfig
  [-a|lo0|et0]`, `verbose`, `dmesg`, `trace` and `labs`; `dmesg` reads the
  console ring, `trace` shows recent syscalls, `ntp`/`dns` run on-demand UDP
  queries and `usb` reports CDC ACM counters. The source map and lab exercises
  are in `freebsd/TEACHING.md`.

## Current limitations

- No MMU: userland runs unprivileged under PSP/MPU with per-stack isolation
  and kernel-pointer validation, but all processes share one flat address
  space; `fork` copies the active user stack and `vfork` emulates parent
  blocking. Unprivileged userland threads are timer-preempted via
  SysTick/PendSV; kernel threads still switch cooperatively at safe points.
- No full `vfs_subr.c`/`namei`; the port uses a small VFS name cache over
  `VOP_LOOKUP` and a focused `sysent` subset (now with rename/truncate/
  statfs and process groups). Ramfs is in-memory (18 inodes, 1 KiB per file);
  `/etc/authorized_keys` and the SSH host key persist in two reserved flash
  sectors. `statfs` is fixed-size and the userland selftest places its large
  `struct statfs` in the shared RW user page at `0x2007a000`.
- The default host key is generated per device as ECDSA P-256; RSA host keys
  are accepted only when provisioned in the flash host-key slot. Without
  provisioning, authorized_keys seeds the demo RSA fixture from
  `freebsd/include/authorized_key.h`.
- Ethernet/ARP/LLTABLE/route/rmlock code is imported from FreeBSD 15.2, but
  `net/if.c`/`if_attach`/ifaddr management remains minimal port glue; DHCP is
  a custom client in `dhcp.c` over real FreeBSD UDP sockets.
- The USB CDC console is an EP0/EP2 device driver serviced by the USBCTRL IRQ
  (with polled fallback during early boot); no DMA. Device OUT buffer controls
  carry the receive capacity and `LAST` bit (the simulator ignored length 0
  without `LAST`, but real RP2350 hardware delivered no bulk OUT bytes until
  fixed). Output switches from UART0 to USB CDC when a host enumerates the
  device; input accepts both. The final image depends on the Pico SDK core-1
  startup for RP2350 PLL/clock setup; standalone base/loopback images are
  teaching/simulator targets. Pre-provisioned keys are in raw flash sectors
  outside the UF2 image.
- The interactive `/dev/console` shell shares the SSH command set but has no
  pipes, globbing, history or TAB completion; `exit`/`logout` keep it active.
  UART0 and USB input feed the same RX ring, so if both sources carry the same
  characters (rp2350sim `-input` drives both) commands appear twice.
- The simulator loads ELF directly or boots a UF2 flash image; `task uf2`
  packages the merged ELF with `picotool` (the boot flow was verified by
  loading `build/pico2bsd.uf2` in rp2350sim).

## Build and run

Requires FreeBSD 15.2 source. The build looks for it at:

1. `$FREEBSD_SRC`
2. `.cache/15.2-RELEASE/src/usr/src` (created by `scripts/fetch_freebsd.sh`)
3. `../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src` (current workspace)

```sh
./freebsd/build.sh           # standalone base kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh             # boot standalone on rp2350sim (USB CDC/UART0 console)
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
python3 scripts/test_freebsd_flash.py  # provisioned key auth + host-key persistence
```

Top-level `./build.sh`, `./run.sh`, and `task build/run/test/ui` use this
final image.

### Waveshare RP2350B-Plus-W

A second board target uses the same FreeBSD kernel with an RP2350B (QFN80,
16 MB flash) and CYW43439 on GP36–GP39:

```sh
./freebsd/build_plusw.sh   # build/freebsd-waveshare_rp2350b_plus_w.elf (+ pico2bsd alias)
WIFI_SSID=My24GHzAP WIFI_PASS=secret ./freebsd/build_plusw.sh  # real hardware creds
./freebsd/run_plusw.sh     # boot on rp2350sim with plusw board description
./freebsd/test_plusw.sh    # full SSH/DHCP/VFS test on plusw
task plusw:build/run/test
```

The Pico SDK board header is `boards/waveshare_rp2350b_plus_w.h`; the
rp2350sim board definition is `boards/waveshare_rp2350b_plus_w.yaml`. Flash
layout/FreeBSD SRAM split are unchanged; the larger 16 MB flash leaves the
key-store sectors and firmware headroom untouched. The GitHub Pages site in
`dist/` hosts the port-only source viewer and captured boot trace at the root,
with side-by-side/commented `Qwen4-35B-A3B` annotations generated by the same
`freebsd-src-comment` annotator as the upstream browser (`annotations/`,
`scripts/annotate_pico2bsd.sh`), and a WebAssembly build of the rp2350sim UI
with this final firmware under `demo/` (`task dist:build` / `task dist:serve`;
workflow `.github/workflows/pages.yml`).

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
  images, with a 16 KiB stack at top. `.data` has SRAM VMA and a flash LMA in
  the XIP flash region; `start.S` copies it from `__data_load_start` into
  `__data_start..__data_end` at reset before zeroing `.bss`. The merge script
  preserves ELF physical/virtual addresses and `build_uf2.sh` packs every
  flash-address segment (including `.data`) into the UF2. Link the
  Cortex-M33 `thumb/v8-m.main/nofp/libgcc.a` multilib, not the default
  ARM-state archive (which faults on M33).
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
- rp2350sim loads ELF directly or boots a UF2; `scripts/build_uf2.sh`
  (`task uf2`) packages the final merged ELF as an RP2350 UF2.
