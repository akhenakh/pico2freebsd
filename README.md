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
`rp2350sim-ui` gave us a reproducible testbench for each subsystem before
running on real hardware.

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
./freebsd/test_final.sh       # build + end-to-end final image test (Final OK)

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

**The port is functional and experimental.** Boot output uses descriptive
FreeBSD-style messages (VM/UMA, ramfs mount, `lo0`/`et0`, DHCP, `sshd`). The
port lives under `freebsd/` and builds unmodified FreeBSD 15.2-RELEASE sources
from an external source tree together with Cortex-M33 port glue:

- **Boot and kernel core:** real SYSINIT boot; no-MMU VM/UMA/malloc; locks,
  sleepqueue, callouts and ULE scheduler; SysTick/PendSV hardware tick and
  userland preemption.
- **VFS and userland:** VFS ramfs (18 inodes, 1 KiB files), FreeBSD `sysent`
  syscall table, ELF32 loader for `/bin/hello`, `/dev` character vnodes
  (`null`, `zero`, `console`), unprivileged PSP/MPU Thumb userland with
  per-process stack isolation, copyin validation (`EFAULT`), `fork`/`wait4`,
  `vfork`, `execve` and user signal handlers.
- **Loopback networking:** standalone FreeBSD `mbuf`/socket/`netinet` loopback
  TCP/UDP selftest.
- **Ethernet and DHCP:** raw CYW43439 Ethernet core 1 + FreeBSD `et0`/ARP/IPv4/
  UDP stack, and a DHCPv4 client that rewrites the `et0` ifaddr, broadcast,
  hash bucket and gateway nexthop; `ifconfig` reports address/mask/gateway/
  DNS/DHCP state.
- **Kernel SSH-2:** SSH-2 server inside the FreeBSD kernel on core 0 over the
  real FreeBSD TCP socket stack and raw Ethernet bridge (password and RSA
  public-key auth, exec and interactive shell, ramfs/observability commands).
  `/etc/authorized_keys` and the host key persist in reserved flash sectors.
- **Observability:** shell commands `ps`, `vmstat`, `sysctl`, `route`, `arp`,
  `netstat`, `ntp`, `verbose`, `dmesg`, `trace`, `labs`; `task uf2` packages
  the final merged ELF as an RP2350 UF2 with `picotool`. Source map and labs
  are in `freebsd/TEACHING.md`.

### FreeBSD port commands

```sh
./freebsd/build.sh          # standalone base kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh            # rp2350sim UART0 console
./freebsd/test.sh           # build + assert base boot/VM/locks/VFS selftests
./freebsd/test_loopback.sh  # standalone loopback TCP/UDP selftest
./freebsd/test_ethernet.sh  # raw-Ethernet DHCP + ARP + UDP/NTP selftest
./freebsd/test_ssh.sh       # kernel SSH + VFS/et0/key-auth test
./freebsd/test_final.sh     # final image end-to-end test (Final OK)
```

Details, memory layout, imported FreeBSD sources vs port glue, and remaining
limitations are in `freebsd/README.md`.

## Taskfile tasks

| Task | Description |
|---|---|
| `build`, `clean`, `rebuild` | final FreeBSD image lifecycle (`build/pico2bsd.elf`) |
| `dist:build`, `dist:serve` | build browser WASM UI + firmware into `dist/`; serve locally |
| `run` | boot final image on `rp2350sim` until sshd listens |
| `console` | boot final image with an interactive simulator console |
| `test`, `ci` | build and run the final end-to-end test |
| `ssh` | connect to a running board's `127.0.0.1:2222` forward (`root`/`freebsd`) |
| `size` | `arm-none-eabi-size` of the final image |
| `freebsd:build/run/test` | standalone base kernel target |
| `freebsd:loopback:build/run/test` | standalone loopback TCP/UDP selftest |
| `freebsd:ethernet:build/run/test` | raw Ethernet DHCP/ARP/UDP/NTP selftest |
| `freebsd:ssh:build/run/test` | kernel SSH image end-to-end test |
| `freebsd:final:build/run/test` | final FreeBSD image end-to-end test |
| `ui`, `ui:snapshot` | run `rp2350sim-ui` on the final image / headless snapshot |
| `boards:check` | validate `boards/pico2bsd.yaml` |

## Repository layout

```
freebsd/                   real FreeBSD 15.2 RP2350 kernel port, build scripts,
                           patches, include overrides, userland and tests
CMakeLists.txt             Pico SDK build for the core-1 raw CYW43439 bridge
                           (pico2bsd_netraw, CYW43_LWIP=0)
build.sh, run.sh           final FreeBSD image helpers (build/pico2bsd.elf)
boards/pico2bsd.yaml       rp2350sim board: RP2350A, CYW43439 AP, :2222 -> :22 forward
boards/waveshare_rp2350b_plus_w.{h,yaml}  RP2350B 16 MB board header + simulator board
dist/                      GitHub Pages static site: WASM rp2350sim UI + firmware/pico2bsd.elf
.github/workflows/pages.yml  rebuilds wasm UI and deploys dist/ to GitHub Pages
scripts/                   fetch_freebsd.sh; WASM dist builder/patch; UF2 helper; final SSH tests

src/                       core-1 raw bridge: main.c, rawbridge.c/.h,
                           rawbridge_abi.h, heap.c; SSH host-key fixture
                           (ssh_host_key.h)
```

## Remaining limitations

- No MMU: userland runs unprivileged with PSP/MPU stack isolation and
  kernel-pointer validation, but all processes share one flat address space
  (code/args mapped read-only or shared, `fork` copies the user stack,
  `vfork` emulates parent blocking). Kernel threads still switch cooperatively;
  unprivileged userland threads are timer-preempted via SysTick/PendSV.
- No full `vfs_subr.c`/`namei`; the port uses a small VFS name cache over
  `VOP_LOOKUP` and a focused FreeBSD `sysent` syscall subset.
- Ramfs is static/in-memory (18 inodes, 1 KiB per file); no general
  flash-backed filesystem yet. A small ROM `flash_op`-backed key store does
  persist `/etc/authorized_keys` and the SSH host key across boots in two
  reserved flash sectors (works with rp2350sim `-flash` and on hardware).
- SSH host key is still the demo RSA key from `src/ssh_host_key.h` on first
  boot, then read back from the flash key store; per-device key generation is
  future work.
- Networking still uses the minimal port Ethernet/ARP/route edge rather than
  full FreeBSD `sys/net/if.c`, `if_ethersubr`, LLTABLE and route code; DHCP is
  implemented in `dhcp.c` over real FreeBSD UDP sockets.
- Real-hardware USB CDC console on the FreeBSD core is not implemented; the
  simulator loads the ELF directly and `task uf2` wraps the merged ELF with
  `picotool`.
