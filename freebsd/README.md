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
    buffers; output: `rp2350: VM: <N> pages; UMA ready` and
    `rp2350: UMA malloc/free self-test passed`.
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
    the `sx` and wakes thread 1: `rp2350: locking/sleepqueue/callout self-test passed`.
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
    `rp2350: VFS/ramfs/syscall/userland self-test passed`.
  - Full FreeBSD `vfs_subr.c`/namecache/exec plumbing is not imported yet;
    the port VFS core resolves paths directly over `VOP_LOOKUP` and executes
    the flat image in privileged thread mode (no MMU/MPU isolation).
- **M6a — DONE:** real FreeBSD mbuf/socket/netinet stack on loopback (lo0).
  - M6a is a standalone core-0 image (`M6_NET=1 ./freebsd/build.sh` ->
    `build/freebsd-rp2350-m6.elf`) linked at full SRAM `0x20000000` with a
    `0x7f000` RAM aperture; flat userland still loads at `0x20078000`.
  - Imported and compiled mostly unmodified from FreeBSD 15.2:
    `sys/kern/{uipc_mbuf,uipc_mbuf2,uipc_sockbuf,uipc_socket,uipc_domain,kern_mbuf,subr_epoch,subr_hash,subr_unit}.c`,
    `sys/libkern/{jenkins_hash,strcat,strnlen,inet_ntoa}.c`,
    `sys/crypto/siphash/siphash.c`, `sys/contrib/ck/src/ck_epoch.c`, and
    `sys/netinet/` `in`, `in_proto`, `in_pcb`, `in_rmx`, `ip_input`,
    `ip_output`, `ip_icmp`, `ip_id`, `ip_options`, `ip_reass`, `raw_ip`,
    `tcp_input`, `tcp_output`, `tcp_subr`, `tcp_timer`, `tcp_usrreq`,
    `tcp_hostcache`, `tcp_reass`, `tcp_sack`, `tcp_syncache`, `tcp_ecn`,
    `tcp_timewait`, `udp_usrreq`, `in_mcast`, `igmp`, `cc/cc`,
    `cc/cc_newreno`. `opt_inet.h` enables `INET`; CK builds with
    `CK_USE_CC_BUILTINS=1` so Cortex-M33 gets `dmb`/`ldrex` instead of
    ARMv6 CP15 barriers.
  - Port glue in `sys/arm/rp2350/m6_net.c` supplies the missing dataplane
    edge: a static IFF_LOOPBACK `lo0` ifnet/`in_ifaddr` (plus its
    `INADDR_HASH` entry), one `fib4_lookup` nexthop for `127/8`, minimal
    `if_*`/`ifa_*` helpers, portable little-endian Internet checksums,
    credentials/prison0 for kernel-originated sockets, and a small deferred
    software-RX ring for `netisr_queue(NETISR_IP, ...)` so loopback packets
    are drained after the sender unlocks/advances TCP state (also polled from
    `cpu_idle`). `m6_stubs.c` covers optional hooks (kqueue/select wakeups,
    AIO/sendfile, jail restrictions, link-layer tables, taskqueues, sysctl
    handlers) not used by the loopback path.
  - A kthread runs a kernel self-test over `127.0.0.1`: creates a TCP
    listener, connects a client via the real three-way handshake, accepts
    with `solisten_dequeue`/`soaccept`, exchanges data both ways with
    `sosend`/`soreceive`, then does a UDP bind/sendto/recvfrom exchange.
    Output: `rp2350: lo0: up, loopback 127.0.0.1/8 ...`, `rp2350: TCP loopback self-test passed ...`,
    `rp2350: UDP loopback self-test passed ...`,
    `rp2350: mbuf/socket/netinet loopback self-test passed`.
- **M6b — DONE:** raw CYW43439 Ethernet bridge core 1 + FreeBSD `et0` stack.
  - A new Pico SDK target `pico2bsd_netraw` (`src/main_m6.c`, `src/rawbridge.c`,
    `src/rawbridge_abi.h`) links `pico_cyw43_arch_poll` with `CYW43_LWIP=0`,
    so core 1 contains only the CYW43439 driver/async context and no
    lwIP/mbedTLS/SSH. Core 1 joins Wi-Fi, sends raw frames with
    `cyw43_send_ethernet()`, receives them in `cyw43_cb_process_ethernet()`,
    and exposes a 4-slot TX/RX shared-SRAM ring (`struct rb_shared`,
    address extracted into `build/generated/m6b_raw_addrs.h`).
  - `sys/arm/rp2350/m6b_bridge.c` adds a minimal port Ethernet `et0` ifnet
    (MAC from CYW43439, static 10.0.2.15/24), a small ARP cache/responder,
    on-link + default-gateway `fib4_lookup()` nexthops for `10.0.2.0/24`,
    and a deferred RX poll combined with the M6a netisr drain.  The kernel
    selftest resolves `10.0.2.2` via a real ARP request/reply over Wi-Fi,
    then sends a 48-byte NTP UDP request through the real FreeBSD
    `udp_send`/`ip_output`/mbuf stack and verifies the echoed NTP reply from
    the simulator, received via `et0` -> `ip_input` -> UDP socket:
    `rp2350: et0: raw Ethernet bridge up ...`, `rp2350: et0: ARP 10.0.2.2 resolved ...`,
    `rp2350: et0: UDP/NTP self-test passed`.
  - Memory rebalance: raw core 1 ends at SRAM `0x200062a8` and is bounded by
    `HEAP_LIMIT=0x20008000`; the FreeBSD M6b kernel starts at `0x20008000`
    (`0x77000` aperture, userland still at `0x20078000`, stack
    `0x2007b000-0x2007f000`, 78 free VM pages after the M6c tunable/stack
    changes below).  The M3 kthread pool has 8 threads with 4 KiB stacks.
  - Full FreeBSD `if_ethersubr`/`netinet/if_ether`/LLTABLE/route are still
    replaced by the minimal `m6b_bridge.c` edge; IPv4 is statically
    configured (no DHCP client yet), and core 1 has no SSH.
- **M6c — DONE:** SSH-2 server inside the FreeBSD kernel on core 0.
  - `sys/arm/rp2350/m6c_ssh.c` implements the kernel SSH-2 protocol/crypto
    server (Curve25519-SHA256, RSA-2048 host key, AES-128-CTR, HMAC-SHA2-256,
    password auth) on the FreeBSD socket API: `socreate`/`sobind`/`solisten`/
    `solisten_dequeue`/`sosend`/`soreceive` over the real FreeBSD TCP stack
    and the M6b `et0` raw-Ethernet bridge.  It listens on `10.0.2.15:22`.
  - mbedTLS is compiled into the FreeBSD kernel with kernel allocator/platform
    hooks (`rp2350_mbedtls_config.h`, `freebsd/include/mbedtls-compat/`),
    AES ROM tables, and reduced mbedTLS kernel context/buffers.
  - The SSH shell executes local commands on core 0 against the FreeBSD ramfs
    (`uname`, `cat`, `ls`, `pwd`, `echo`, `whoami`, `ifconfig`, `help`) and
    supports interactive sessions.  Waiting loops yield via `kern_yield()`
    so the cooperative scheduler still runs M3/network threads.
  - The port sizes FreeBSD network tunables for the 520 KiB SRAM (`ipq`
    reassembly, TCP syncache/hostcache/tcb hash tables) through built-in
    `getenv_int()` defaults, shrinks the imported sleep-queue table to 32
    chains, and uses 4 KiB kthread stacks so mbedTLS handshake work does not
    overflow the sshd thread stack (77 VM pages in the M6c/M6d image).  The
    M6c boot selftests still run M1–M6b; `./freebsd/test_m6c.sh` asserts them
    plus OpenSSH exec and interactive sessions over the simulator's
    `127.0.0.1:2222 -> 10.0.2.15:22` forward (`M6c OK`).
- **M7c — DONE (timer tick + SSH key auth):**
  - Cortex-M33 SysTick now ticks at 100 Hz from the vector table and pends
    PendSV every tick as a deferred reschedule hook (`rp2350_systick_isr`/
    `rp2350_pendsv_isr`); `rp2350_poll_time` consumes hardware tick counts for
    FreeBSD `ticks`/`sched_clock`, and the M3 selftest logs
    `rp2350: SysTick/PendSV ticks=... pendsv=...`.  Scheduling remains
    cooperative at kernel safe points; full preemptive switching and
    unprivileged MPU isolation are still future work.
  - SSH public-key authentication is supported.  The sshd seeds
    `/etc/authorized_keys` from `freebsd/include/m7c_authorized_key.h`, sends
    RFC 8308 `server-sig-algs` via `SSH_MSG_EXT_INFO`, handles
    `publickey` probe/PK_OK, and verifies `rsa-sha2-256`/`rsa-sha2-512`/
    `ssh-rsa` signatures with mbedTLS (`m7c_auth.c`).  Password auth remains
    enabled; `scripts/test_freebsd_m6c.py` (and the M6d test) verifies
    password, interactive, publickey, and DHCP/file checks in one boot.
  - The demo test key fixture is `scripts/m7c_ssh_test_key`; the authorized
    key is seeded into the ramfs.  Persisted per-device host keys, MPU
    userland isolation, USB CDC console on the FreeBSD core and real-hardware
    picobin/UF2 packaging remain deferred and are listed under limitations.
- **M7b — DONE:** larger ramfs, corrected syscall errors, and shell file ops.
  - Ramfs now provides 10 inodes with 1 KiB files (was 8 × 512 B), and
    `rp_sys_open`/`read`/`write`/`close`/`getdirentries`/`mkdir`/`unlink`
    consistently return negative errno values to the SVC dispatcher.
  - The flat Thumb userland test creates `/etc`, writes and verifies a
    768-byte `/etc/motd`, checks `mkdir`/`unlink`, and still exercises
    `open`/`read`/`write`/`getdirentries`; output shows
    `rp2350: loaded ...-byte userland image` and the ramfs selftest.
  - The kernel SSH shell now supports `ls [PATH]`, `cat PATH`,
    `echo TEXT [> PATH]`, `mkdir PATH`, `rm PATH`, `pwd`, `whoami`,
    `uname`, and DHCP-aware `ifconfig`.  Shell scratch buffers live in the
    per-session heap context rather than on the 4 KiB kthread stack.
- **M7a — DONE:** DHCPv4 client and dynamic IPv4 configuration on `et0`.
  - `sys/arm/rp2350/m7_dhcp.c` opens a FreeBSD UDP socket bound to port 68,
    sends DHCPDISCOVER/DHCPREQUEST via broadcast (with `SO_BROADCAST` and
    Ethernet broadcast handling in `m6b_bridge.c`), parses OFFER/ACK options
    (address, mask, router, DNS, lease, server id), and rewrites the et0
    ifaddr, broadcast address, hash bucket and default-gateway nexthop via
    `rp_m6b_configure()`.
  - `ifconfig` on the kernel SSH shell now reports the DHCP-derived address,
    mask, broadcast, gateway, DNS and lease state; the boot log prints
    `rp2350: DHCP lease 10.0.2.15 mask 255.255.255.0 gw 10.0.2.2
    dns 10.0.2.3 lease 86400s`.  M6b/m6c/m6d tests assert the lease.
- **M6d / cleanup — DONE:** final FreeBSD SSH image and top-level default.
  - `M6D_NET=1 ./freebsd/build.sh` builds the final `M6d` variant from the
    same M6c/M7 kernel/SSH sources; `build_m6d.sh` merges it with the raw
    CYW43439 core-1 bridge into `build/freebsd.elf` (`build/freebsd-m6d.elf`
    is an identical copy).  The M6d boot/SSH log tag is `M6d`.
  - Top-level `./build.sh` now builds this final image and aliases it as
    `build/pico2bsd.elf`; `./run.sh` boots it to sshd-ready and
    `task build/run/test/ui` target it.
- **M8 — DONE (teaching/fidelity pass):** real syscall table, ELF loader,
  processes/fork/wait, device vnodes, clock/preemption accounting, and
  observability tooling.
  - The SVC dispatcher calls through a FreeBSD `struct sysent` table
    (`SYS_exit/fork/wait4/read/write/open/close/unlink/lseek/fstat/getpid/
    getuid/geteuid/getppid/execve/mkdir/getdirentries`) using `struct
    sysentvec`, with errno returned via the carry convention. `/bin/hello` is
    a real ELF32 EM_ARM PT_LOAD executable built by `mkelf.py` and loaded by
    `rp_elf_load()`; `execve` copies `argv`/`envp` into the user arg area and
    enters with `argc/argv/envp` in r0-r2 (flat fallback remains).
  - `fork` allocates a real FreeBSD proc/thread, copies the parent's active
    user stack into the child kthread stack, and resumes the child through a
    synthetic Thread-mode exception frame so fork returns 0 in the child and
    the pid in the parent. `wait4` blocks on the child and returns the encoded
    exit status; each process has its own fd table inherited from the parent.
    The userland selftest runs fork/child exit(7)/wait4 and checks status.
  - Ramfs grew to 18 inodes, added a 16-entry VFS name cache, and gained
    `/dev/{null,zero,console}` character vnodes through `VOP_READ`/`VOP_WRITE`;
    `lseek` and `fstat` use real `VOP_GETATTR` metadata.
  - SysTick accounting exposes hardclock/statclock/softclock counters;
    `rp_svc_dispatch` calls `rp2350_preempt_point()` to advance callouts and
    record pending preemption. SVC return re-enables interrupts and preemption
    remains at cooperative/syscall safe points (no interrupt-context switch or
    unprivileged MPU userland yet).
  - The kernel SSH shell adds `ps`, `vmstat`, `sysctl`, `route`, `arp`,
    `netstat`, `ntp`, `verbose`, `dmesg`, `trace`, and `labs`. `dmesg` reads a
    console ring; `trace` shows recent syscalls; `ntp` performs an on-demand
    UDP NTP query through the FreeBSD socket stack. `scripts/build_uf2.sh`
    (`task uf2`) wraps the final merged ELF as an RP2350 UF2 via `picotool`.
    The source map and lab exercises are in `freebsd/TEACHING.md`.

- **M9 — DONE (kernel/user boundary and fidelity):**
  - Userland runs unprivileged (`CONTROL.nPRIV=1`) on a dedicated PSP stack; each user process has a 2 KiB PSP stack region and
    the SVC handler reads the hardware frame from PSP while keeping kernel
    frames on MSP.
  - Cortex-M33 PMSAv8 MPU regions restrict unprivileged access to the user
    code page (RO/X), argument/data page (RW/XN), the current process's
    stack region (RW/XN, region 2, updated in `cpu_switch`) and the 32-byte
    user-entry trampoline; kernel SRAM/PPB and other processes' stacks are
    not mapped for userland. `PRIVDEFENA` keeps privileged kernel code
    working.
  - SysTick pends PendSV; the PendSV handler saves the interrupted PSP
    register frame and yields through ULE for timer-driven preemption of
    unprivileged userland threads (`SysTick/PendSV ... preempts=N`). Kernel
    threads still switch cooperatively at safe points.
  - Syscall pointer arguments (`path`, read/write buffers, `stat`, `argv`,
    `envp`, `wait4` status, etc.) are validated against the user address
    ranges and return `EFAULT` for kernel addresses; userland tests this.
  - `cpu_switch`/`cpu_throw` save and restore PSP per thread so blocking
    syscalls and fork/wait resume the correct user frame. Fixed `bintime()`
    to build a real 64-bit fractional bintime (fixes callout/SSH timeouts),
    and gave SysTick higher priority than SVC so ticks keep firing while
    idle is entered from a parked syscall.
  - Added `kill(pid, sig)` plus user signal handlers: `sigaction` installs
    default/ignore/handler actions, `sigprocmask` manages the signal mask,
    pending signals are delivered through a user-stack signal frame to the
    handler with LR pointing at a small injected `sigreturn` restorer, and
    `sigreturn` restores the interrupted register/stack context. `wait4`
    returns `EINTR` when interrupted by a delivered signal (userland retries).
    Termination wait status is encoded for `wait4`. Added `vfork` (parent
    blocks until child exit/exec; child stack is copied like fork rather than
    shared), `fstatat`, and real FreeBSD `ipstat`/`tcpstat`/`udpstat` counters
    in shell `netstat`.
  - Added a flash-backed key store (`sys/arm/rp2350/rp_flash.c`) using the
    RP2350 boot ROM `flash_op` service and two reserved 4 KiB sectors at the
    top of the 4 MiB flash. `/etc/authorized_keys` and the SSH host key DER are
    persisted and reloaded on subsequent boots; rp2350sim `-flash` verifies
    writes=7 on first boot and writes=0 on reload. The host key material is
    still the demo key on first boot (per-device generation remains future).
  - Still no MMU/per-process page tables (MPU isolation is per-stack over a
    shared flat image; `vfork` copies the stack and only emulates parent
    blocking), no full FreeBSD `if_ethersubr`/LLTABLE/route import, and no USB
    CDC console on the FreeBSD core.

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
- M6b/M7's FreeBSD network stack is a real mbuf/socket/netinet stack over a
  minimal port Ethernet/ARP/route edge, not full FreeBSD `sys/net/if.c`,
  `if_ethersubr`, `netinet/if_ether`, LLTABLE or route code. IPv4 is
  configured by the M7a DHCP client (bootstrap address is rewritten from the
  lease); on-link and default-gateway nexthops remain minimal port glue.
- Real-hardware USB CDC console on the FreeBSD core is not implemented; the
  simulator loads the ELF directly and `task uf2` wraps the merged ELF with
  `picotool`.

## Build and run

Requires FreeBSD 15.2 source. The build looks for it at:

1. `$FREEBSD_SRC`
2. `.cache/15.2-RELEASE/src/usr/src` (created by `scripts/fetch_freebsd.sh`)
3. `../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src` (current workspace)

```sh
./freebsd/build.sh      # -> build/freebsd-rp2350.elf (standalone M1-M4)
./freebsd/run.sh        # boot standalone on rp2350sim, UART0 console
./freebsd/test.sh       # build + assert M1-M4 selftests

M6_NET=1 ./freebsd/build.sh  # standalone M6a FreeBSD lo0 stack -> build/freebsd-rp2350-m6.elf
./freebsd/run_m6.sh          # boot M6a on rp2350sim
./freebsd/test_m6.sh         # build + assert M1-M6 loopback TCP/UDP selftest

./freebsd/build_m6b.sh       # raw CYW43439 core1 + FreeBSD core0 -> build/freebsd-m6b.elf
./freebsd/run_m6b.sh         # boot M6b with CYW43439 board
./freebsd/test_m6b.sh        # build + assert raw-Ethernet ARP + UDP/NTP selftest

./freebsd/build_m6c.sh       # raw CYW43439 core1 + FreeBSD core0 SSH -> build/freebsd-m6c.elf
./freebsd/run_m6c.sh         # boot M6c with CYW43439 board (SSH on 10.0.2.15:22)
./freebsd/test_m6c.sh        # build + assert M6c SSH/VFS/et0 end-to-end

./freebsd/build_m6d.sh       # final M6d/M7 image -> build/freebsd.elf (+ freebsd-m6d.elf)
./freebsd/run_m6d.sh         # boot final image with CYW43439 board
./freebsd/test_m6d.sh        # build + assert final SSH/VFS/DHCP/key-auth/et0 test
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

Expected M1 output on UART0:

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
  `0x10000000` (standalone/M6a) or `0x10100000` (M6b/M6c/M6d), SRAM at
  `0x20048000` for standalone M1-M4, `0x20000000` (length `0x7f000`) for
  standalone M6a, or `0x20008000` (length `0x77000`, after raw CYW43439
  core 1) for M6b/M6c/M6d, 16 KiB stack at top. Loader uses ELF physical addresses, so `.data` is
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
- Credentials, signals, vfork and most BSD syscalls are not ported yet; the
  M8 syscall layer is a focused `sysent` subset with ELF32 exec, fork/wait4
  and per-process fds for single-address-space userland. See
  `freebsd/TEACHING.md` for the source map.
- The FreeBSD core uses SVCall for syscalls, SysTick/PendSV for timer ticks and
  user preemption, and the Cortex-M33 MPU for unprivileged userland stack
  isolation; there is no MMU.
- ELF is loaded directly by rp2350sim; UF2 packaging is available through
  `scripts/build_uf2.sh` (`task uf2`).
