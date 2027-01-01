# FreeBSD/RP2350 (Pico2BSD)

> **Experimental, teaching-oriented port.** This is not a production
> FreeBSD platform port. It exists to make real FreeBSD 15.2 kernel source
> (SYSINIT, VM/UMA, locks, scheduler, VFS, mbuf/socket/netinet, SSH) observable
> and hackable on a small Cortex-M33 board. Expect port glue, reduced feature
> coverage, no MMU isolation, and a focused FreeBSD-ABI userland rather than a
> complete FreeBSD userland.

A bootable **FreeBSD 15.2-derived port for the Raspberry Pi Pico 2 W**
(RP2350A, dual Cortex-M33, 520 KiB SRAM, 4 MiB flash, CYW43439 Wi-Fi).

This port was developed and verified with
[**rp2350sim**](https://github.com/akhenakh/rp2350sim), the open-source RP2350 /
CYW43439 simulator. rp2350sim was essential to bringing up the port: its
cycle-level RP2350 core, CYW43439 gSPI model, virtual Wi-Fi AP and
`rp2350sim-ui` gave us a reproducible testbench for every milestone from M1 to
M7 before running on real hardware.

The primary image now runs the real FreeBSD-derived kernel on core 0 and only
a raw CYW43439 Ethernet bridge on core 1:

- **Core 0:** FreeBSD `init_main`/SYSINIT boot, no-MMU `vm_page`/UMA/malloc,
  FreeBSD mutex/sx/rwlock/sleepqueue/callout and ULE scheduler, FreeBSD
  vnode/VOP ramfs + unprivileged PSP/MPU Thumb userland with copyin checks,
  real FreeBSD `mbuf`/socket/`netinet`
  TCP/UDP/IPv4 stack over `et0`, DHCPv4 client, `et0`/ARP/IPv4 edge, and an
  SSH-2 server inside the kernel (password and RSA public-key auth, exec and
  interactive shell, ramfs file commands).
- **Core 1:** Pico SDK CYW43439 Wi-Fi driver plus a raw Ethernet frame bridge
  (`CYW43_LWIP=0`); no lwIP, mbedTLS or SSH on core 1 in the final image.
- **Hardware timer:** Cortex-M33 SysTick 100 Hz tick + PendSV preemption
  handler; unprivileged userland threads are timer-preempted, with
  hardclock/softclock accounting; kernel threads still switch cooperatively.

No GPL code is used; everything is BSD/MIT/Apache-2.0 permissive (see
`LICENSE`, `LICENSE-APACHE-2.0`, `NOTICE`).

## Quick start

Requirements: `arm-none-eabi-gcc`, CMake, Ninja, Pico SDK 2.x, Python 3 and
`../rp2350sim/rp2350sim`.

```sh
./build.sh                    # final FreeBSD image -> build/pico2bsd.elf (alias of build/freebsd.elf)
./run.sh                      # run on rp2350sim; keep terminal open, SSH from another
./freebsd/test_m6d.sh         # build + end-to-end final image test (M6d OK)

# or through the Taskfile:
task build                    # final FreeBSD image
task run                      # run final image for interactive SSH (Ctrl-C to stop)
task test                     # final DHCP/SSH/VFS/et0 end-to-end test
task ui                       # desktop UI on the console tab (live reload)
task ui:snapshot              # headless UI frame -> build/ui-console.png
task uf2                      # package final ELF -> build/pico2bsd.uf2 (picotool)
task --list                   # all tasks
```

The default build joins the simulator's virtual AP (`Test Network` /
`secret123`) and gets `10.0.2.15` via DHCP. Override credentials with
`WIFI_SSID=... WIFI_PASS=... ROOT_PASSWORD=... ./build.sh`. The board file
`boards/pico2bsd.yaml` forwards host `127.0.0.1:2222` to guest `10.0.2.15:22`:

```sh
ssh -p 2222 root@127.0.0.1 uname -a          # password: freebsd
ssh -p 2222 -t root@127.0.0.1               # interactive shell
```

Examples of supported SSH shell commands:

```text
uname -a
ls [PATH]
cat PATH
echo TEXT > PATH
mkdir PATH
rm PATH
ifconfig
ps
vmstat
sysctl
route
arp
netstat
ntp
verbose
dmesg
trace
labs
pwd
whoami
help
```

## Waveshare RP2350B-Plus-W target

The same FreeBSD/RP2350 kernel also builds for the **Waveshare
RP2350B-Plus-W** (RP2350B QFN80, 16 MB flash, CYW43439 on GP36–GP39):

```sh
./freebsd/build_plusw.sh      # -> build/pico2bsd-waveshare_rp2350b_plus_w.elf
./freebsd/run_plusw.sh        # run on rp2350sim plusw board
./freebsd/test_plusw.sh       # end-to-end SSH/DHCP/VFS test on plusw
# or:
task plusw:build
task plusw:run
task plusw:test
```

Board support lives in `boards/waveshare_rp2350b_plus_w.h` (Pico SDK board
header, RP2350B/CYW pins/16 MB flash) and
`boards/waveshare_rp2350b_plus_w.yaml` (rp2350sim board). Flash key
persistence works on both 4 MB and 16 MB parts.

## Browser demo (WebAssembly)

The GitHub Pages site at
[**akhenakh.github.io/pico2freebsd**](https://akhenakh.github.io/pico2freebsd/)
is the real `rp2350sim` Shirei UI compiled to WebAssembly and placed in the
`dist/` directory, preconfigured for the `pico2bsd` board and
`firmware/pico2bsd.elf` on the **Console** tab.  It runs the final
FreeBSD/RP2350 image in the browser, including the DHCP lease, ARP/NTP
selftests, SysTick/PendSV timer and kernel SSH daemon startup (the browser
uses an in-page CYW43439 DHCP/ARP/NTP responder; host SSH ports and external
networking are not available in the browser).

```sh
task dist:build         # rebuild final firmware + WASM UI into dist/
task dist:serve         # serve dist/ at http://127.0.0.1:8789
```

`dist/` is rebuilt and deployed to GitHub Pages by
`.github/workflows/pages.yml`; the small rp2350sim patch that adds the
`pico2bsd` board and browser CYW43439 responder lives in
`scripts/rp2350sim-pico2bsd.patch`.  Changing the firmware used by the demo
is a matter of rebuilding with `./build.sh` and running `task dist:build`.

## Real FreeBSD kernel port (`freebsd/`)

**The port is functional and experimental.** Development was organized in
milestones (M1–M9); those names are development history only and no longer
appear in the boot console. Boot output uses descriptive FreeBSD-style
messages (VM/UMA, ramfs mount, `lo0`/`et0`, DHCP, `sshd`). The staged port
lives under `freebsd/` and builds unmodified FreeBSD 15.2-RELEASE sources from
an external source tree together with Cortex-M33 port glue:

- **M1–M4:** real SYSINIT boot; no-MMU VM/UMA/malloc; locks, sleepqueue,
  callouts and ULE scheduler; VFS ramfs (18 inodes, 1 KiB files), FreeBSD
  `sysent` syscall table and ELF32 loader for `/bin/hello`, `/dev` character
  vnodes (`null`, `zero`, `console`), and flat Thumb userland.
- **M5 (legacy):** dual-core FreeBSD core 0 + Pico SDK CYW43439/lwIP/SSH core 1
  mailbox prototype.  Still buildable and tested as a legacy compatibility
  image; M5's `0x20048000` memory split is preserved.
- **M6a:** standalone FreeBSD `mbuf`/socket/`netinet` loopback TCP/UDP
  selftest.
- **M6b:** raw CYW43439 Ethernet core 1 + FreeBSD `et0`/ARP/IPv4/UDP stack.
- **M6c/M6d:** SSH-2 inside the FreeBSD kernel on core 0 over the real FreeBSD
  TCP socket stack and raw Ethernet bridge; M6d is the final FreeBSD image
  (`build/freebsd.elf`, `build/freebsd-m6d.elf`, top-level `build/pico2bsd.elf`).
- **M7a:** DHCPv4 client; parses OFFER/ACK options and rewrites the `et0`
  ifaddr, broadcast, hash bucket and gateway nexthop; `ifconfig` reports
  address/mask/gateway/DNS/DHCP state.
- **M7b:** expanded ramfs (10 × 1 KiB), corrected syscall errno returns,
  larger userland file/mkdir/unlink test, and shell file commands (`echo >`,
  `mkdir`, `rm`, `ls PATH`).
- **M7c:** Cortex-M33 SysTick 100 Hz hardware timer + PendSV hook, and SSH RSA
  public-key authentication (`rsa-sha2-256`/`rsa-sha2-512`/`ssh-rsa`) with
  `/etc/authorized_keys` seeded from `freebsd/include/m7c_authorized_key.h`.
- **M9 kernel/user boundary and fidelity:** userland runs unprivileged on PSP
  with Cortex-M33 MPU restrictions and only the current process's stack region
  mapped; kernel/user copyin validation (`EFAULT`); PSP save/restore across
  context switches; SysTick -> PendSV timer preemption of userland threads;
  fixed microsecond `bintime` conversion; `sigaction`/`sigprocmask`/`sigreturn`
  user signal handlers with `kill` delivery and `wait4` `EINTR` interruption;
  `vfork` parent blocking until child exit/exec; `fstatat`; and real
  `net.inet` counters in `netstat`.
- **M8 teaching/fidelity pass:** FreeBSD `struct sysent`/`sysentvec` syscall
  dispatch, ELF32 exec loader with `argv`/`envp`, `fork`/`wait4` with copied
  user stacks and per-process fd tables, `lseek`/`fstat`, a VFS name cache,
  `/dev` character vnodes, kernel clock/preemption counters, and shell
  observability commands (`ps`, `vmstat`, `sysctl`, `route`, `arp`, `netstat`,
  `ntp`, `verbose`, `dmesg`, `trace`, `labs`). `task uf2` packages the final
  merged ELF as an RP2350 UF2 with `picotool`. Source map and labs are in
  `freebsd/TEACHING.md`.

### FreeBSD port commands

```sh
./freebsd/build.sh      # standalone M1-M4 kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh        # rp2350sim UART0 console
./freebsd/test.sh       # build + assert M1-M4 selftests
./freebsd/test_m5.sh    # legacy M5 SSH/VFS/mailbox end-to-end test
./freebsd/test_m6.sh    # M6a loopback TCP/UDP selftest
./freebsd/test_m6b.sh   # M6b raw-Ethernet ARP + DHCP + UDP/NTP selftest
./freebsd/test_m6c.sh   # M6c kernel SSH + DHCP/VFS/key-auth test
./freebsd/test_m6d.sh   # final M6d/M7 image end-to-end test (M6d OK)
```

Details, memory layout, imported FreeBSD sources vs port glue, and remaining
limitations are in `freebsd/README.md`.

## Archived legacy prototype

The original Pico2BSD prototype (core 0 Pico SDK shell/ramfs, core 1
CYW43439 + lwIP + mbedTLS SSH) remains in `src/`, `sys/`, `compat/`, and
`vendor/` and is buildable/testable separately:

```sh
task legacy:build       # -> build/legacy/pico2bsd.elf + .uf2
task legacy:test        # boot/Wi-Fi/DHCP/DNS/ping/HTTP/SSH legacy checks
task legacy:run         # boot legacy image to the pico2bsd shell prompt
```

## Taskfile tasks

| Task | Description |
|---|---|
| `build`, `clean`, `rebuild` | final FreeBSD image lifecycle (`build/pico2bsd.elf`) |
| `dist:build`, `dist:serve` | build browser WASM UI + firmware into `dist/`; serve locally |
| `run` | boot final image on `rp2350sim` until sshd listens |
| `console` | boot final image with an interactive simulator console |
| `test`, `ci` | build and run the final M7 end-to-end test |
| `ssh` | connect to a running board's `127.0.0.1:2222` forward (`root`/`freebsd`) |
| `size` | `arm-none-eabi-size` of the final image |
| `legacy:build`, `legacy:run`, `legacy:test`, `legacy:ui` | archived core-1 lwIP/SSH prototype |
| `freebsd:build/run/test` | standalone M1–M4 kernel target |
| `freebsd:m5:build/run/test` | legacy M5 dual-core mailbox image |
| `freebsd:m6:build/run/test` | M6a standalone loopback TCP/UDP selftest |
| `freebsd:m6b:build/run/test` | M6b raw Ethernet ARP/DHCP/UDP/NTP selftest |
| `freebsd:m6c:build/run/test` | M6c kernel SSH end-to-end test |
| `freebsd:m6d:build/run/test` | final M6d/M7 FreeBSD image end-to-end test |
| `ui`, `ui:snapshot` | run `rp2350sim-ui` on the final image / headless snapshot |
| `boards:check` | validate `boards/pico2bsd.yaml` |

## Repository layout

```
freebsd/                   real FreeBSD 15.2 RP2350 kernel port, build scripts,
                           patches, include overrides, userland and tests
CMakeLists.txt             Pico SDK builds: legacy pico2bsd / pico2bsd_net and
                           raw-bridge pico2bsd_netraw targets; FreeBSD libkern
build.sh, run.sh           final FreeBSD image helpers (build/pico2bsd.elf)
build_legacy.sh, run_legacy.sh  archived legacy prototype helpers
boards/pico2bsd.yaml       rp2350sim board: RP2350A, CYW43439 AP, :2222 -> :22 forward
dist/                      GitHub Pages static site: WASM rp2350sim UI + firmware/pico2bsd.elf
.github/workflows/pages.yml  rebuilds wasm UI and deploys dist/ to GitHub Pages
scripts/                   fetch_freebsd.sh; WASM dist builder/patch; final SSH tests; legacy test_net.py
lwipopts.h                 legacy lwIP NO_SYS poll configuration

src/                       legacy prototype sources and M6 raw bridge:
                           main.c, main_m5.c, main_m6.c, rawbridge.c/.h, fs, shell,
                           net, wifi, ssh (legacy core-1 stack), ssh_host_key.h
sys/arm/rp2350/            legacy Pico SDK platform glue
compat/                    minimal FreeBSD headers for legacy libkern build
vendor/freebsd/            FreeBSD 15.2-RELEASE sys/libkern subset (unmodified)
```

## Remaining limitations

- No MMU/MPU: flat userland runs privileged and shares the kernel address
  space; syscall pointers are trusted. SysTick/PendSV provide hardware ticks
  and a reschedule hook, but kernel threads still switch cooperatively.
- No full `vfs_subr.c`/`namei`/namecache, no `vfork`/`execve` loader yet; the
  flat userland blob is loaded at boot.
- Ramfs is static/in-memory (18 inodes, 1 KiB per file); no general
  flash-backed filesystem yet. A small ROM `flash_op`-backed key store does
  persist `/etc/authorized_keys` and the SSH host key across boots in two
  reserved flash sectors (works with rp2350sim `-flash` and on hardware).
- SSH host key is still the demo RSA key from `src/ssh_host_key.h` on first
  boot, then read back from the flash key store; per-device key generation is
  future work.
- M6b/M7 networking still uses the minimal port Ethernet/ARP/route edge rather
  than full FreeBSD `sys/net/if.c`, `if_ethersubr`, LLTABLE and route code;
  DHCP is implemented in `m7_dhcp.c` over real FreeBSD UDP sockets.
- Real-hardware USB CDC console on the FreeBSD core and picobin/UF2 packaging
  for the final image are not implemented; the simulator loads the ELF
  directly. The legacy prototype still produces `pico2bsd.uf2` under
  `build/legacy/`.
