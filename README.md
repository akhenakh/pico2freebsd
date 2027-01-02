# FreeBSD/RP2350 (Pico2BSD)

> **Experimental, teaching-oriented port.** Not a production FreeBSD platform.
> It runs real FreeBSD 15.2 kernel source (SYSINIT, VM/UMA, locks, scheduler,
> VFS, mbuf/socket/netinet, SSH) on a small Cortex-M33 board, with port glue,
> reduced coverage, no MMU isolation and a focused FreeBSD-ABI userland.

A bootable **FreeBSD 15.2-derived port for the Raspberry Pi Pico 2 W**
(RP2350A, dual Cortex-M33, 520 KiB SRAM, 4 MiB flash, CYW43439 Wi-Fi) and the
**Waveshare RP2350B-Plus-W** (RP2350B, 16 MiB flash, CYW43439 on GP36–GP39).

Developed and verified with [**rp2350sim**](https://github.com/akhenakh/rp2350sim),
the open-source cycle-level RP2350/CYW43439 simulator. No GPL code is used;
licenses are BSD/MIT/Apache-2.0 permissive (see `LICENSE`,
`LICENSE-APACHE-2.0`, `NOTICE`).

## What runs

- **Core 0 (FreeBSD):** real `mi_startup()`/SYSINIT boot, no-MMU
  `vm_page`/UMA/malloc, locks/sleepqueue/callouts and ULE scheduler,
  vnode/VOP ramfs with rename/truncate/statfs, unprivileged PSP/MPU Thumb
  userland (syscalls, `fork`/`wait4`, `vfork`, `execve`, signals), real
  FreeBSD `mbuf`/socket/`netinet` TCP/UDP/IPv4 over `lo0` and `et0`, imported
  `if_ethersubr`/ARP/LLTABLE/route/radix/nhop, DHCPv4, DNS, and an SSH-2 server
  inside the kernel (password and RSA public-key auth, exec and interactive
  shell).
- **Core 1 (Pico SDK):** CYW43439 Wi-Fi driver plus raw Ethernet bridge
  (`CYW43_LWIP=0`); no lwIP, mbedTLS or SSH on core 1.
- **Console:** UART0 early console then USB CDC ACM device driver (USBCTRL IRQ
  with polled fallback); input accepts both UART0 and USB, and an interactive
  `/dev/console` shell (`pico2bsd#`) shares the SSH shell command set.
- **Timing:** Cortex-M33 TIMER0/SysTick 100 Hz clock; unprivileged userland is
  preempted via PendSV, kernel threads switch cooperatively.
- **SSH keys:** first boot generates a per-device ECDSA P-256 host key from the
  RP2350 hardware TRNG and persists it in flash; provisioned RSA host keys are
  accepted too.

## Quick start

Requirements: `arm-none-eabi-gcc`, clang/lld, CMake, Ninja, Pico SDK 2.x,
Python 3 and `../rp2350sim/rp2350sim`.

```sh
./build.sh                    # final image -> build/pico2bsd.elf (alias of build/freebsd.elf)
./run.sh                      # boot on rp2350sim; keep open and SSH from another terminal
./freebsd/test_final.sh       # build + end-to-end test (prints Final OK)
python3 scripts/test_freebsd_flash.py  # flash key provisioning/persistence test
```

Taskfile shortcuts:

```sh
task build / run / test       # final image, simulator run, end-to-end test
task console / ssh            # interactive simulator console / SSH to 127.0.0.1:2222
task uf2                      # package build/pico2bsd.uf2 (picotool)
task ui / ui:snapshot         # desktop rp2350sim-ui / headless snapshot
task flash:test               # flash key persistence test
task --list                   # all tasks
```

The default build joins the simulator's virtual AP (`Test Network` /
`secret123`) and gets `10.0.2.15` via DHCP. Override with
`WIFI_SSID=... WIFI_PASS=... ROOT_PASSWORD=... ./build.sh`. Real hardware needs
a **2.4 GHz WPA2** (or open) AP; the CYW43439 does not support 5 GHz. The
simulator forwards host port 2222 to guest port 22:

```sh
ssh -p 2222 root@127.0.0.1 uname -a     # password: freebsd
ssh -p 2222 -t root@127.0.0.1          # interactive shell
```

Shell commands include `uname -a`, `ls`, `cat`, `echo >`, `mkdir`, `rm`, `mv`,
`df`, `ps`, `vmstat`, `sysctl`, `ifconfig`, `route`, `arp`, `netstat`, `ntp`,
`dns`, `usb`, `dmesg`, `trace`, `verbose`, `labs`, `pwd`, `whoami`, `help`.

## Waveshare RP2350B-Plus-W

The same kernel builds for the RP2350B board (16 MiB flash, CYW43439 on
GP36–GP39):

```sh
./freebsd/build_plusw.sh      # -> build/pico2bsd-waveshare_rp2350b_plus_w.elf
./freebsd/run_plusw.sh
./freebsd/test_plusw.sh       # end-to-end SSH/DHCP/VFS test
# or: task plusw:build / plusw:run / plusw:test
```

Board files: `boards/waveshare_rp2350b_plus_w.{h,yaml}` and
`boards/pico2bsd.yaml`. Hardware validation on the Plus-W covers UF2 boot, USB
CDC enumeration, 2.4 GHz WPA2 DHCP/ARP/DNS, kernel SSH, ramfs writes, flash
host-key persistence and the `/dev/console` shell.

## Flash keys and UF2

Two reserved 4 KiB flash sectors hold keys (`0x3fe000` `authorized_keys`,
`0x3ff000` host key DER) inside the first 4 MiB on both flash sizes.
`task uf2` packages code/data flash segments (including the `.data` load
image); UF2 does not include the key sectors.

```sh
python3 scripts/provision_keys.py --flash build/flash.bin --size 4M \
    --authorized-key ~/.ssh/id_rsa.pub
python3 scripts/provision_keys.py --flash build/flash.bin --clear-host-key
../rp2350sim/rp2350sim -boards boards/pico2bsd.yaml -board pico2bsd \
    -fw build/freebsd.elf -flash build/flash.bin
```

Without pre-provisioning, first boot generates the ECDSA host key and seeds
the demo authorized key from `freebsd/include/authorized_key.h`.

## GitHub Pages site

[**akhenakh.github.io/pico2freebsd**](https://akhenakh.github.io/pico2freebsd/)
is generated into `dist/` and deployed by `.github/workflows/pages.yml`:

- **Source viewer** — port code plus 39 mirrored unmodified FreeBSD 15.2
  sources under `sys/`. C/header pages include clickable functions/types/
  macros/fields/variables with signature popovers, same-variable highlighting,
  quick-search symbols, `#fn`/`#L` anchors, pagination and side-by-side/
  commented AI annotations (`Qwen4-35B-A3B` from `freebsd-src-comment`).
  Upstream files outside the mirror link to
  [freebsd-commented](https://akhenakh.github.io/freebsd-commented/).
- **Boot Guide** (`boot.html`) — self-contained guide with board diagrams,
  architecture, SYSINIT/memory/network chapters, packet-flow player, source
  drawer, build/SSH labs and a 28-step reading sequence
  (`scripts/site/boot2.html`).
- **Boot Sequence** (`boot-sequence.html`) — separate real rp2350sim console
  capture with line-by-line explanations and source references.
- **Web Demo** (`dist/demo/`) — rp2350sim Shirei UI compiled to WebAssembly
  with the final firmware; opens on the Console tab with an in-page CYW43439
  DHCP/ARP/DNS/NTP responder and interactive `pico2bsd#` shell.

```sh
task site:build    # regenerate static viewer + Boot Guide + boot sequence into dist/
task dist:build    # firmware + viewer + WASM demo into dist/
task dist:serve    # serve dist/ at http://127.0.0.1:8789
task annotate      # annotate port C/header/assembly files via local llama.cpp
```

Mirrored files under `sys/` are reference-only; builds still compile from an
external FreeBSD 15.2 source tree (`$FREEBSD_SRC`, `.cache/15.2-RELEASE/...`,
or `../freebsd-src-comment/.cache/...`). Annotation sidecars live under
`annotations/` (port) and `annotations/sys/` (39 upstream mirrors).

## More FreeBSD targets

```sh
./freebsd/build.sh          # standalone base kernel -> build/freebsd-rp2350.elf
./freebsd/test.sh           # base boot/VM/locks/VFS selftests
./freebsd/test_loopback.sh  # loopback TCP/UDP + retransmit selftest
./freebsd/test_ethernet.sh  # raw Ethernet DHCP/ARP/NTP selftest
./freebsd/test_ssh.sh       # kernel SSH + VFS/et0/key-auth test
```

Details, memory layout, imported sources and limitations live in
`freebsd/README.md`; source map and labs are in `freebsd/TEACHING.md`.

## Repository layout

```
freebsd/        FreeBSD 15.2 RP2350 port: machine layer, build scripts,
                patches, include overrides, userland and tests
src/            core-1 raw CYW43439 bridge (main.c, rawbridge.c/.h, heap.c)
sys/            39 mirrored unmodified FreeBSD 15.2 sources (viewer only)
annotations/    Qwen4-35B-A3B sidecars (port + mirrored upstream)
boards/         Pico 2 W and Waveshare RP2350B-Plus-W board definitions
dist/           GitHub Pages site: viewer, Boot Guide, boot trace, Web Demo,
                firmware/pico2bsd.elf
scripts/        build_site.py + code_symbols.py + site/ (viewer/Boot Guide),
                annotate_pico2bsd.sh + annotator-content/, WASM/UF2/key helpers
build.sh, run.sh, CMakeLists.txt, Taskfile.yml
```

## Limitations

- **No MMU:** userland is unprivileged with PSP/MPU stack isolation and
  kernel-pointer validation, but all processes share one flat address space;
  `fork` copies the user stack and `vfork` emulates blocking.
- **Small ramfs:** 18 inodes, 1 KiB files, small VFS name cache, focused
  `sysent` subset; no general flash filesystem. Only `/etc/authorized_keys`
  and the SSH host key persist in flash.
- **Networking glue:** imported `net/if_llatbl.c`, `if_ethersubr.c`,
  `if_ether.c`, route/radix/nhop and `netinet`; `net/if.c`/ifaddr management
  remains minimal. The boot NTP check expects an NTP responder on the DHCP
  gateway (rp2350sim provides one); on a LAN without one it logs a timeout and
  continues.
- **Console/shell:** no pipes, globbing, history or tab completion; `exit`/
  `logout` keep the console shell active. UART0 and USB input share one RX
  ring, so driving both at once duplicates input.
- **Final image startup:** combines the Pico SDK core-1 startup (clocks, raw
  Wi-Fi) with the FreeBSD core-0 kernel; standalone base/loopback targets are
  simulator-oriented.
