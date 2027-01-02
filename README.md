# FreeBSD/RP2350 (Pico2BSD)

> **Experimental, teaching-oriented port.** This is not a production
> FreeBSD platform port. It exists to make real FreeBSD 15.2 kernel source
> (SYSINIT, VM/UMA, locks, scheduler, VFS, mbuf/socket/netinet, SSH) observable
> and hackable on a small Cortex-M33 board. Expect port glue, reduced feature
> coverage, no MMU isolation, and a focused FreeBSD-ABI userland rather than a
> complete FreeBSD userland.

A bootable **FreeBSD 15.2-derived port for the Raspberry Pi Pico 2 W**
(RP2350A, dual Cortex-M33, 520 KiB SRAM, 4 MiB flash, CYW43439 Wi-Fi) and the
Waveshare RP2350B-Plus-W (RP2350B, 16 MB flash, CYW43439 on GP36–GP39).

This port was developed and verified with
[**rp2350sim**](https://github.com/akhenakh/rp2350sim), the open-source RP2350 /
CYW43439 simulator. rp2350sim was essential to bringing up the port: its
cycle-level RP2350 core, CYW43439 gSPI model, virtual Wi-Fi AP and
`rp2350sim-ui` gave us a reproducible testbench for each subsystem before
running on real hardware.

The primary image runs the real FreeBSD-derived kernel on core 0 and only a
raw CYW43439 Ethernet bridge on core 1:

- **Core 0:** FreeBSD `init_main`/SYSINIT boot, no-MMU `vm_page`/UMA/malloc,
  FreeBSD mutex/sx/rwlock/sleepqueue/callout and ULE scheduler, FreeBSD
  vnode/VOP ramfs with rename/truncate/statfs and process-group syscalls,
  unprivileged PSP/MPU Thumb userland with copyin checks, real FreeBSD
  `mbuf`/socket/`netinet` TCP/UDP/IPv4 stack over `et0`, imported FreeBSD
  `if_ethersubr`/`netinet/if_ether`/LLTABLE/route/radix/nhop, DHCPv4 client,
  DNS resolver, and an SSH-2 server inside the kernel (password and RSA
  public-key auth, exec and interactive shell, ramfs/observability shell).
- **Core 1:** Pico SDK CYW43439 Wi-Fi driver plus a raw Ethernet frame bridge
  (`CYW43_LWIP=0`); no lwIP, mbedTLS or SSH on core 1 in the final image.
- **Console and boot:** USB CDC ACM console (USBCTRL IRQ with polled fallback) implemented directly on the
  RP2350 USB device controller in the FreeBSD core (UART0 is used until USB
  enumerates, then output switches to USB CDC; input accepts both), plus an
  interactive `/dev/console` shell (`pico2bsd#`) sharing the SSH shell command
  set. The kernel copies its initialized `.data` load image from flash at
  reset, so the same merged image boots from rp2350sim ELF or a real RP2350
  UF2.
- **SSH keys:** first boot generates a per-device ECDSA P-256 host key from
  the RP2350 hardware TRNG and persists it in flash; RSA host keys remain
  accepted if provisioned. `scripts/provision_keys.py` writes flash
  `authorized_keys`/host-key slots for a raw flash image.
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
python3 scripts/test_freebsd_flash.py  # provisioned key auth + host key persistence

# or through the Taskfile:
task build                    # final FreeBSD image
task run                      # run final image for interactive SSH (Ctrl-C to stop)
task test                     # final DHCP/SSH/VFS/et0/DNS/TCP stress test
task flash:test               # flash key provisioning/persistence test
task ui                       # desktop UI on the console tab (live reload)
task ui:snapshot              # headless UI frame -> build/ui-console.png
task uf2                      # package final ELF -> build/pico2bsd.uf2 (picotool)
task --list                   # all tasks
```

The default build joins the simulator's virtual AP (`Test Network` /
`secret123`) and gets `10.0.2.15` via DHCP. Override credentials with
`WIFI_SSID=... WIFI_PASS=... ROOT_PASSWORD=... ./build.sh` (or
`./freebsd/build_plusw.sh`); setting any of these reconfigures the Pico CMake
cache even if it already exists. For real hardware the SSID must match a
**2.4 GHz WPA2** (or open) access point: the CYW43439 is 2.4 GHz-only, and a
5 GHz-only or misspelled SSID reports `no matching 2.4GHz SSID`. The board file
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
mv FROM TO
df / statfs
ifconfig [-a | lo0 | et0]
route [add|del]
arp
netstat
ntp
dns NAME
ps
vmstat
sysctl
usb
verbose
dmesg
trace
labs
pwd
whoami
help
```

## Flash keys and UF2

Key store slots are two reserved 4 KiB sectors in the first 4 MiB of flash
(`0x3fe000` `authorized_keys`, `0x3ff000` host private-key DER). On first boot
an empty host-key slot is filled with a freshly generated ECDSA P-256 key
using RP2350 TRNG entropy; subsequent boots reuse it with no flash write.

```sh
# Create/extend a raw 4 MiB (or 16 MiB) flash image with a provisioned key:
python3 scripts/provision_keys.py --flash build/flash.bin --size 4M \
    --authorized-key ~/.ssh/id_rsa.pub
python3 scripts/provision_keys.py --flash build/flash.bin --clear-host-key

# Boot with that flash backing file on rp2350sim:
../rp2350sim/rp2350sim -boards boards/pico2bsd.yaml -board pico2bsd \
    -fw build/freebsd.elf -flash build/flash.bin
```

`task uf2` packages the merged ELF flash segments (including the `.data` load
image) as an RP2350 UF2. Booting `build/pico2bsd.uf2` directly in rp2350sim
is verified; UF2 flashing supplies code/data, not the separate key sectors —
use `provision_keys.py` on a raw flash image when preloading keys, otherwise
first boot generates the host key and seeds the demo authorized key.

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
persistence uses the same reserved sectors within the first 4 MiB on both
4 MB and 16 MB parts.

## GitHub Pages: source viewer, boot trace and Web Demo

The GitHub Pages site at
[**akhenakh.github.io/pico2freebsd**](https://akhenakh.github.io/pico2freebsd/)
is a static source viewer for the port-specific and changed code plus local
mirrors of the 39 imported FreeBSD 15.2 kernel sources:

- **Home / Source Files** — the RP2350 machine layer, port headers/userland,
  the two patches applied to upstream FreeBSD 15.2, the core-1 CYW43439 raw
  bridge, board definitions and build/test tooling, plus the unmodified
  FreeBSD 15.2 kernel files mirrored under `sys/` (`sys/kern`, `sys/vm`,
  `sys/net`, `sys/netinet`, `sys/crypto/siphash`). Port C, header and assembly
  files carry AI-assisted annotations generated by the same
  `freebsd-src-comment` annotator and local llama.cpp `Qwen4-35B-A3B` model
  used for the upstream browser, shown side by side with the source and as a
  full commented copy; the mirrored upstream files carry the existing
  upstream `Qwen4-35B-A3B` sidecars where available. Files longer than 400
  lines are paginated (`<file>.pN.html`) with the same global
  `#L`/`#S`/`#A` line anchors and the active tab preserved through
  `?view=annotated|source|commented`. C/header source pages have clickable
  function, type, typedef, macro, field and variable symbols with hover/focus
  signature popovers (built by the local `scripts/code_symbols.py` analyzer),
  same-variable binding highlighting on hover/focus, `#fn-<line>` definition
  anchors, and symbol entries in quick search. References to the mirrored files open
  locally at the exact line; other unmodified FreeBSD references link to
  [akhenakh.github.io/freebsd-commented](https://akhenakh.github.io/freebsd-commented/).
- **Boot Guide** (`boot.html`) — a self-contained developer guide through how
  Pico2BSD works: board diagrams for Pico 2 W and Waveshare
  RP2350B-Plus-W, the boot ROM and two-core image handoff from the Pico SDK
  program to `start.S`/`mi_startup()`, the real FreeBSD SYSINIT walk with port
  handlers, no-MMU VM/UMA, TIMER0/SysTick + ULE scheduler, MPU/PSP userland,
  the console/USB path, imported FreeBSD networking with an interactive
  packet-flow player, kernel SSH-2 and the interactive `/dev/console` shell.
  Prose sections are followed by a 28-step ordered sequence with an in-page
  source drawer, source-map chips, build/SSH commands and shell labs; links
  open local viewer pages (and `freebsd-commented` only for files outside the
  local mirror). Source template lives in `scripts/site/boot2.html`
  (`scripts/build_site.py` injects the local-file/annotation maps).
- **Boot Sequence** — a separate real rp2350sim console capture of the final
  `build/freebsd.elf` image (`boot-sequence.html`), with collapsible lines,
  explanations and local port/mirror / external upstream source references;
  linked from the Boot Guide rather than embedded in it.
- **Web Demo** (`dist/demo/`) — the real `rp2350sim` Shirei UI compiled to
  WebAssembly with the final firmware, preconfigured for `pico2bsd` on the
  **Console** tab. It runs FreeBSD 15.2 on core 0 with the raw CYW43439 bridge
  on core 1 in the browser, including the DHCP lease, ARP/NTP selftests, TCP
  stress/retransmit selftest, SysTick/PendSV timer, kernel SSH daemon startup
  and the interactive `pico2bsd#` console shell. Click the Console panel and
  type `help`, `uname -a` or `ifconfig -a`; console keystrokes are sent only
  to USB CDC OUT so characters are not duplicated by UART0. The browser uses
  an in-page CYW43439 DHCP/ARP/DNS/NTP responder; host SSH ports and external
  networking are not available.

```sh
task dist:build         # rebuild final firmware + source viewer + WASM demo into dist/
task site:build         # regenerate only the static source viewer
task annotate           # annotate port C/header/assembly files via local llama.cpp
task dist:serve         # serve dist/ at http://127.0.0.1:8789
```

Mirrored upstream files under `sys/` are unmodified FreeBSD 15.2 copies for
local browsing only; the port build still compiles from the external FreeBSD
15.2 source tree. Their existing annotation sidecars are mirrored under
`annotations/sys/` (all 39 files, copied from `freebsd-src-comment`). Port-side
annotations are stored as sidecars under `annotations/`
(`<path>.annotated.Qwen4-35B-A3B`). `scripts/annotate_pico2bsd.sh` builds a
small port-only SQLite index and invokes
`../freebsd-src-comment/bin/freebsd-src-comment annotate` with the local
llama.cpp endpoint (`http://127.0.0.1:11434/v1`), the port boot context in
`scripts/annotator-content/`, and coverage review enabled; generated
`freebsd/include/opt/*.h` one-line config headers are excluded. `task
annotate` resumes by skipping existing sidecars; pass `-force` or explicit
paths after `--`. `scripts/build_site.py` renders the viewer and boot trace
(Pygments highlighting, the same diffview line alignment rules as
`freebsd-src-comment`, vendored Chroma/Iosevka assets); `scripts/build_wasm_dist.sh`
rebuilds the Shirei UI into `dist/demo/` from the pinned rp2350sim snapshot
with `scripts/rp2350sim-pico2bsd.patch` (only the Pico2BSD board entry, the
browser-local CYW43439 DHCP/ARP/NTP responder and the `webPrepareBoard` hook
that keeps the CYW43439 model in the browser; the upstream snapshot now
includes the hardware-parity and console input fixes from the handoff).
`dist/` is rebuilt and deployed to GitHub Pages
by `.github/workflows/pages.yml`. Changing the firmware used by the demo is a
matter of rebuilding with `./build.sh` and running `task dist:build`.

## Real FreeBSD kernel port (`freebsd/`)

**The port is functional and experimental.** Boot output uses descriptive
FreeBSD-style messages (VM/UMA, ramfs mount, `lo0`/`et0`, DHCP, `sshd`). The
port lives under `freebsd/` and builds unmodified FreeBSD 15.2-RELEASE sources
from an external source tree together with Cortex-M33 port glue:

- **Boot and kernel core:** real SYSINIT boot; no-MMU VM/UMA/malloc; locks,
  sleepqueue, callouts and ULE scheduler; SysTick/PendSV hardware tick and
  userland preemption; flash-to-RAM `.data` copy and zeroed `.bss`.
- **Console and shell:** UART0 early console, USB CDC ACM device driver
  (USBCTRL IRQ with polled fallback, `usb_cdc.c`) and an interactive
  `/dev/console` shell (`console_shell.c` over the shared `shell.c` engine) in
  the FreeBSD core; `/dev/console`, dmesg ring and `usb` counters.
- **VFS and userland:** VFS ramfs (18 inodes, 1 KiB files) with rename,
  truncate/ftruncate, statfs/fstatfs and process-group/session syscalls;
  FreeBSD `sysent` syscall table, ELF32 loader for `/bin/hello`, `/dev`
  character vnodes (`null`, `zero`, `console`), unprivileged PSP/MPU Thumb
  userland with per-process stack isolation, copyin validation (`EFAULT`),
  `fork`/`wait4`, `vfork`, `execve` and user signal handlers.
- **Networking:** real FreeBSD `mbuf`/socket/`netinet` TCP/UDP/IPv4 over
  `lo0` and `et0`, imported `if_ethersubr`/`netinet/if_ether`/LLTABLE/
  route/radix/nhop code, DHCPv4 client, DNS resolver over UDP, and a 4 KiB
  TCP stream stress test plus dropped-packet RTO retransmit selftest.
- **Kernel SSH-2:** SSH-2 server inside the FreeBSD kernel on core 0 over the
  real FreeBSD TCP socket stack and raw Ethernet bridge (password and RSA
  public-key auth, exec and interactive shell, ramfs/observability commands).
  `/etc/authorized_keys` and the per-device host key persist in reserved flash
  sectors.
- **Observability:** shell commands `ps`, `vmstat`, `sysctl`, `route`,
  `arp`, `netstat`, `ntp`, `dns`, `usb`, `verbose`, `dmesg`, `trace`, `labs`;
  `task uf2` packages the final merged ELF as an RP2350 UF2 with `picotool`.
  Source map and labs are in `freebsd/TEACHING.md`.

### FreeBSD port commands

```sh
./freebsd/build.sh          # standalone base kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh            # rp2350sim console (USB CDC/UART0)
./freebsd/test.sh           # build + assert base boot/VM/locks/VFS selftests
./freebsd/test_loopback.sh  # standalone loopback TCP stress/retransmit selftest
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
| `dist:build`, `dist:serve` | build source viewer + browser WASM demo + firmware into `dist/`; serve locally |
| `site:build` | regenerate only the static source viewer and boot trace into `dist/` |
| `annotate` | annotate Pico2BSD C/header/assembly sources with local llama.cpp (`scripts/annotate_pico2bsd.sh`) |
| `run` | boot final image on `rp2350sim` until sshd listens |
| `console` | boot final image with an interactive simulator console |
| `uf2` | package final ELF as `build/pico2bsd.uf2` |
| `test`, `ci` | build and run the final end-to-end test |
| `flash:test` | provisioning + host-key flash persistence test |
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
sys/                       mirrored unmodified FreeBSD 15.2 kernel sources (39
                           imported files; viewer/reference only, not compiled)
annotations/               Qwen4-35B-A3B .annotated sidecars mirroring source paths
                           (port + mirrored upstream; rendered in the viewer)
boards/pico2bsd.yaml       rp2350sim board: RP2350A, CYW43439 AP, :2222 -> :22 forward
boards/waveshare_rp2350b_plus_w.{h,yaml}  RP2350B 16 MB board header + simulator board
dist/                      GitHub Pages site: source viewer + boot.html/boot-sequence.html at root,
                           demo/ WASM rp2350sim UI, firmware/pico2bsd.elf
.github/workflows/pages.yml  rebuilds viewer + wasm UI and deploys dist/ to GitHub Pages
scripts/                   build_site.py + code_symbols.py + site/ (viewer generator,
                           C symbol/binding analyzer, assets, boot2.html guide template,
                           boot trace);
                           annotate_pico2bsd.sh + annotator-content/ (AI annotations);
                           fetch_freebsd.sh; build_wasm_dist.sh/patch; UF2 helper;
                           provision_keys.py; final SSH/flash tests

src/                       core-1 raw bridge: main.c, rawbridge.c/.h,
                           rawbridge_abi.h, heap.c
```

## Remaining limitations

- No MMU: userland runs unprivileged with PSP/MPU stack isolation and
  kernel-pointer validation, but all processes share one flat address space
  (code/args mapped read-only or shared, `fork` copies the user stack,
  `vfork` emulates parent blocking). Kernel threads still switch cooperatively;
  unprivileged userland threads are timer-preempted via SysTick/PendSV.
- No full `vfs_subr.c`/`namei`; the port uses a small VFS name cache over
  `VOP_LOOKUP` and a focused FreeBSD `sysent` syscall subset with VFS
  rename/truncate/statfs and process groups.
- Ramfs is static/in-memory (18 inodes, 1 KiB per file); no general
  flash-backed filesystem yet. A small ROM `flash_op`-backed key store
  persists `/etc/authorized_keys` and the SSH host key across boots in two
  reserved flash sectors (works with rp2350sim `-flash` and on hardware).
- The default SSH host key is generated on device as ECDSA P-256; RSA host
  keys are accepted when provisioned into the host-key slot. Without
  provisioning, `/etc/authorized_keys` seeds the demo RSA fixture from
  `freebsd/include/authorized_key.h`.
- Ethernet/ARP/LLTABLE/route code is imported from FreeBSD 15.2, but
  `net/if.c`/`if_attach`/ifaddr management remains minimal port glue, and
  DHCP configuration is a custom client in `dhcp.c` over real FreeBSD UDP
  sockets. The `et0` UDP reachability selftest expects an NTP responder on the
  DHCP gateway (provided by rp2350sim); on a real LAN without one it logs an
  NTP reply timeout but leaves `et0`, DHCP and SSH up.
- USB CDC console is an EP0/EP2 device driver serviced by the USBCTRL IRQ (with polled fallback during early boot); no DMA.
  Both UART0 and USB input feed the console ring, but output moves to USB CDC
  once a host enumerates the device and falls back to UART0 when it is not
  configured. The final image relies on the Pico SDK core-1 startup for RP2350
  PLL/clock setup; standalone base/loopback images are simulator/teaching
  targets rather than hardware-validated clocks. On the Waveshare board, USB
  CDC enumeration, FreeBSD boot, 2.4 GHz WPA2 `et0` DHCP/ARP/DNS, kernel SSH
  exec/shell, RAMFS writes, flash host-key persistence and the interactive
  `/dev/console` shell over USB CDC input are hardware-validated. The
  interactive `/dev/console` shell is built into the Ethernet/SSH image
  variants (`RP2350_NET_ETHERNET`; final image and Plus-W); standalone
  base/loopback teaching images omit it.
- The interactive `/dev/console` shell supports line editing (backspace,
  Ctrl-C, CR/LF) and the same commands as the SSH shell, but has no pipes,
  globbing, command history or TAB completion; `exit`/`logout` keep the
  console shell active. Since UART0 and USB input share one RX ring, driving
  both sources simultaneously (as rp2350sim `-input` does) duplicates input;
  the browser Web Demo sends console keystrokes only to USB CDC OUT.
- UF2 packages the code/data flash segments; pre-provisioned SSH keys live in
  separate flash sectors outside the UF2 image and require a raw flash image
  (or first-boot host-key generation).
