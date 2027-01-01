# Teaching and observability guide

> **Experimental / teaching project.** This is a research and teaching port,
> not a production FreeBSD port. It boots real FreeBSD 15.2 kernel source on a
> bare-metal Cortex-M33 with a small, explicitly documented RP2350 port layer;
> expect simplified subsystems and incomplete FreeBSD compatibility.
Use this guide to separate **upstream FreeBSD code** from **RP2350 glue**, run
the labs from the kernel shell, and inspect what the kernel is doing.

## Source map: upstream FreeBSD vs RP2350 glue

Everything under `freebsd/patches/` is a small, auditable change to upstream
source; the external 15.2-RELEASE tree itself is never edited.

### Unmodified upstream FreeBSD 15.2 files compiled by `freebsd/build.sh`

- **Boot / console / libkern:** `kern/init_main.c` (two port patches under
  `freebsd/patches/`), `kern/subr_prf.c`, `kern/subr_sbuf.c`,
  `kern/subr_msgbuf.c`, `libkern/{bcd,strlen,strlcpy,strncpy,strncmp,strdup,strsep,strcmp,memcmp,memchr,memset,strchr,strcpy}.c`
- **VM / allocator:** `vm/{uma_core,vm_phys,vm_page,vm_domainset,vm_radix}.c`,
  `kern/{kern_malloc,subr_pctrie}.c`
- **Locks / scheduler / time:** `kern/{kern_mutex,kern_rwlock,kern_sx,kern_condvar,subr_sleepqueue,subr_turnstile,kern_timeout,kern_context,subr_lock,kern_synch,sched_ule,kern_switch,kern_idle}.c`
- **VFS interfaces:** generated `vnode_if.c`/`vnode_if.h` from
  `sys/kern/vnode_if.src`; `kern/subr_uio.c`
- **Networking:** `kern/{uipc_mbuf,uipc_mbuf2,uipc_sockbuf,uipc_domain,uipc_socket,kern_mbuf,subr_epoch,subr_hash,subr_unit}.c`,
  `crypto/siphash/siphash.c`, `contrib/ck/src/ck_epoch.c`, and the `netinet/`
  TCP/UDP/IPv4 files listed in `freebsd/README.md`.

### RP2350 port glue (new code in `freebsd/sys/arm/rp2350/`)

- `start.S`, `context.S`, `linker.ld`, `include/pcpu.h`: Cortex-M33 vector
  table, reset, SVC/PendSV/SysTick stubs, cortex context switch, no-MMU linker
  map.
- `machdep.c`: UART0 console, dmesg ring (`dmesg` shell command), UART RX ring,
  panic, machine SYSINIT.
- `kernel_stubs.c`, `vm_stubs.c`: minimal FreeBSD service shims not yet ported
  (sysctl/msgbuf/identity pmap/counter helpers, tunables).
- `sched.c`: RP2350 timer, DPCPU copy, critical sections, `kthread_add` /
  `kproc_kthread_add` pools, ULE hooks, SysTick/PendSV clock accounting and
  syscall-boundary preemption point.
- `vfs.c`: in-memory ramfs over FreeBSD `vnode`/`vop_vector`/`VOP_*`/`uio`,
  small VFS name cache, `/dev/{null,zero,console}` character vnodes, SVC
  syscall dispatcher driven by a `struct sysent`/`struct sysentvec` table,
  ELF32 loader for `/bin/*` with `argv`/`envp`, `fork`/`wait4` stack/context
  copy, per-process fd tables, PMSAv8 MPU user-region setup, user pointer
  validation (`copyin`-style `EFAULT`), and the unprivileged PSP userland
  harness.
- `net.c`, `net_stubs.c`: loopback `ifnet`/FIB4/netisr/checksum/tunable glue
  around the imported `netinet` stack.
- `ethernet.c`: minimal `et0` Ethernet/ARP cache/nexthop edge, core-1 raw
  frame ring consumer, `route`/`arp`/`netstat` dump helpers and on-demand
  UDP `ntp` query through the FreeBSD socket stack.
- `dhcp.c`: UDP-socket DHCPv4 client and `et0` reconfiguration.
- `sshd.c`, `ssh_auth.c`: kernel SSH-2 server, shell commands, password and
  RSA public-key authentication, mbedTLS config in `include/mbedtls-compat/`.
- `rp_flash.c`: ROM `flash_op`-backed key store for the SSH host key and
  `/etc/authorized_keys`.

### Userland and build glue

- `freebsd/userland/user.c`, `user_syscall.S`, `user.ld`: tiny FreeBSD-ABI
  Thumb test program exercising `open/read/write/close/mkdir/unlink/unlink/
  getdirentries/getpid/execve` and `/dev` vnodes.
- `freebsd/userland/hello.S`, `mkelf.py`: `/bin/hello` ELF32 test executable.
- `freebsd/build.sh`: imports upstream `.c` files, applies only
  `freebsd/patches/*.patch`, generates FreeBSD headers, links the image.

## Shell labs (final image, SSH on `10.0.2.15:22`)

The kernel SSH shell exposes the port's observability tools:

| Command | What it shows |
| --- | --- |
| `labs` | Lab menu and source-map pointer |
| `uname`, `whoami`, `pwd` | Image identity and credentials |
| `ls [PATH]`, `cat PATH`, `echo TEXT > PATH`, `mkdir PATH`, `rm PATH` | FreeBSD VFS/ramfs syscalls |
| `ps` | Port thread table: state, priority, wait message |
| `vmstat` | VM page counts, SysTick/PendSV, hardclock/softclock, preempt count |
| `sysctl` | `kern.osrelease`, `hw.*`, `kern.hz`, `vm.stats.*`, clock counters |
| `ifconfig` | `et0` MAC, DHCP ifaddr/mask/broadcast/gateway/DNS, Wi-Fi status |
| `route`, `arp`, `netstat` | IPv4 route edge, ARP cache, `et0`/DHCP counters |
| `ntp` | On-demand UDP NTP query through the FreeBSD socket stack |
| `verbose` | Toggle kernel `bootverbose` and print current value |
| `dmesg` | Boot/console ring captured by the UART console layer |
| `trace` | Ring of recent FreeBSD-ABI syscalls with number, return, errno |

Useful boot markers to follow in the console/WASM log:

- `rp2350: ULE scheduler and locks initialized` -> real `mi_startup()` ran
- `FreeBSD VM: ... pages; UMA ready`, `UMA malloc/free selftest OK`
- `rp2350: ramfs mounted on / (vnode/VOP)`, `rp2350: loaded ... userland image`
- `rp2350: mbuf/socket/netinet loopback self-test passed`
- `rp2350: DHCP lease ...`
- `rp2350: et0: UDP/NTP self-test passed`
- `rp2350: SysTick/PendSV ticks=...`
- `rp2350: sshd listening on 10.0.2.15:22`

## Lab exercises

1. **Boot path:** run `dmesg` and identify which lines come from upstream
   FreeBSD (`kprintf` copyright, `init_main`) versus the RP2350 machine layer.
   Explain why SYSINIT ordering matters.
2. **Syscalls:** run `trace` after a few `ls`/`cat` commands; compare syscall
   numbers and return conventions with FreeBSD's `sys/syscall.h` and
   `sys/sysent.h`. Note that the port uses a FreeBSD `struct sysent` table.
3. **ELF loader:** inspect `/bin/hello` (a tiny ELF32 EM_ARM PT_LOAD image);
   trace `execve("/bin/hello")` and the syscall return path that rewrites the
   SVC frame PC to the ELF entry point.
4. **VFS/device layer:** create a file, list `/dev`, read/write
   `/dev/null`, `/dev/zero`, `/dev/console`, and follow `VOP_LOOKUP`,
   `VOP_READ`, `VOP_WRITE`, `lseek`/`fstat`, and the name cache in
   `vfs.c`.
5. **Clock/preemption:** compare `vmstat` hardclock/softclock/preempt counters
   with `kern.hz`; note that syscalls call `rp2350_preempt_point()` and that
   kernel scheduling still switches cooperatively at safe points.
6. **Network edge:** run `ifconfig`, `route`, `arp`, `netstat` after DHCP and
   compare with the simulator NTP/ARP exchange; identify which layers are
   upstream `netinet` and which are `ethernet.c`/`dhcp.c` glue.
7. **Porting discipline:** pick a file in the source map and inspect only its
   `freebsd/patches/` diff (if any); document what had to change for
   Cortex-M33/no-MMU.
8. **User/kernel boundary:** inspect the MPU regions and PSP/user stack layout
   in `vfs.c`, `context.S`; try `sysctl` (`hw.mpu`,
   `kern.unprivileged_userland`) and `trace` to see a rejected kernel-pointer
   syscall (`EFAULT`) from userland.

## Current teaching boundary

The port stays honest about areas still under construction: userland runs
unprivileged under MPU/PSP with per-process stack isolation and kernel-pointer
validation, and SysTick/PendSV timer-preempts userland threads, but there is
still no MMU/per-process address space (code/args are shared flat, `fork`
copies the user stack, `vfork` emulates parent blocking); kernel threads switch
cooperatively; ramfs is in-memory; and the Ethernet/ARP/route edge is a focused
port layer rather than full `sys/net/if_ethersubr` + LLTABLE/route, though
`netstat` reads real FreeBSD `ipstat`/`tcpstat`/`udpstat` counters. SSH keys
persist in two reserved flash sectors via the RP2350 ROM `flash_op` service
(verify with rp2350sim `-flash`); USB CDC console remains future work. See
`freebsd/README.md` "Current limitations" for the up-to-date list.
