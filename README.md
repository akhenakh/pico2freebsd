# FreeBSD/RP2350 (Pico2BSD)

A working, bootable **FreeBSD-derived port for the Raspberry Pi Pico 2 W**
(RP2350A, dual Cortex-M33, 520 KiB SRAM, 4 MiB flash, CYW43439 Wi-Fi) running
on [`rp2350sim`](../rp2350sim). It boots to a FreeBSD-style kernel and shell on
the USB CDC console and has working Wi-Fi, DHCP, DNS, ICMP echo and TCP/HTTP.

The port is a no-MMU bare-metal kernel bring-up in the spirit of the RP2350
Linux ports, not a re-host of the complete FreeBSD `sys/` tree: the full
FreeBSD kernel assumes an MMU, supervisor modes and a larger memory footprint.
This tree contributes the booting kernel foundation — FreeBSD 15.2 `libkern`
code, a FreeBSD-style machine-independent core, shell and device layer — plus a
BSD-licensed network stack and CYW43439 driver, so the board actually boots,
associates and transfers data. See [Scope and limitations](#scope-and-limitations).

No GPL code is used. Everything is BSD/MIT/permissive; see `LICENSE` and
`NOTICE`.

## Quick start

Requirements: `arm-none-eabi-gcc`, CMake, Ninja, Pico SDK 2.x, Python 3 and
`../rp2350sim/rp2350sim`.

```sh
./build.sh                    # build/pico2bsd.elf + build/pico2bsd.uf2
./run.sh                      # boot on rp2350sim and stop at the prompt
python3 scripts/test_net.py   # full boot + Wi-Fi + DHCP + DNS + ping + HTTP check

# or through the Taskfile:
task build                    # build firmware
task run                      # boot to shell prompt
task test                     # end-to-end boot/Wi-Fi/network checks
task ui                       # desktop UI on the console tab (live reload)
task ui:snapshot              # headless UI frame -> build/ui-console.png
task --list                   # all tasks
```

`run.sh` boots with `boards/pico2bsd.yaml` and stops when `pico2bsd# ` appears.
The default build auto-joins the simulator's virtual AP (`Test Network` /
`secret123`) and gets `10.0.2.15`. Override credentials at build time or change
them from the shell:

```sh
WIFI_SSID="my network" WIFI_PASS="my passphrase" ./build.sh
# or, with an empty default build:
WIFI_SSID= WIFI_PASS= ./build.sh
```

On real hardware, copy `build/pico2bsd.uf2` to the board in BOOTSEL mode. The
console is the USB CDC serial port. The radio firmware is loaded from flash by
the driver; the CYW43 driver license restricts use to Raspberry Pi devices (see
`NOTICE`).

## What works

Verified by `scripts/test_net.py` on `rp2350sim`:

```
ok   boot banner
ok   boot auto-join
ok   uname -a
ok   sysctl kern.ostype
ok   ifconfig
ok   wifi scan
ok   wifi join "Test Network" secret123
ok   dhcp
ok   ping 10.0.2.2 2
ok   fetch http://app.lan:<port>/hello.txt
ok   fetch http://10.0.2.2:<port>/hello.txt
ok   dmesg
ok   fetch payload complete
ok   hostname
all checks passed
```

Boot transcript (USB CDC):

```
FreeBSD/RP2350 0.1
Copyright (c) 1992-2025 The FreeBSD Project.
Copyright (c) 2026 Pico2BSD contributors.

FreeBSD 15.2-RP2350 #1: ... arm
CPU: RP2350A ARM Cortex-M33 r0p4 (150.00-MHz, 2 cores)
real memory = 520 KiB, flash = 4 MiB, no MMU (MPU only)
pico2bsd: FreeBSD libkern (15.2) + lwIP 2.2.1 + CYW43439
pico2bsd: board serial 0000000030004927
kernel: boot complete, entering shell
wlan0: CYW43439 gSPI MAC 02:11:22:33:44:55
wlan0: joining "Test Network" (WPA2-PSK)
wlan0: link up, ssid "Test Network"
pico2bsd#
```

### Shell commands

| Command | Description |
|---|---|
| `help` | command list |
| `uname [-a\|-s\|-n\|-r\|-m\|-v]` | FreeBSD identity (`FreeBSD pico2 15.2-RP2350 ... arm`) |
| `dmesg` | kernel log ring |
| `sysctl [name]` | `kern.*`, `hw.*`, `dev.wifi.*` variables |
| `ifconfig [wlan0]` | SSID, MAC, IPv4 address/netmask/gateway, DHCP, link, RSSI |
| `wifi scan` | CYW43439 scan, lists SSID/BSSID/channel/RSSI/auth |
| `wifi join SSID [PASS]` | associate (WPA2-PSK or open) and obtain a DHCP lease |
| `wifi status` | link and IP summary |
| `dhcp [renew]` | show DHCP lease or restart it |
| `ping HOST [COUNT]` | ICMP echo via lwIP raw sockets |
| `fetch URL`, `wget URL` | HTTP/1.0 GET through DNS + lwIP TCP |
| `hostname [NAME]` | show/set hostname |
| `uptime`, `reboot`, `clear`, `echo` | kernel/shell utilities |

Arguments with spaces can be quoted, e.g.
`wifi join "Test Network" secret123`.

## Taskfile tasks

`Taskfile.yml` wraps the workflow (`task --list` shows all of them):

| Task | Description |
|---|---|
| `build`, `clean`, `rebuild` | firmware build lifecycle; `WIFI_SSID`/`WIFI_PASS` env override defaults |
| `run` | boot on `rp2350sim` and stop at the shell prompt |
| `console` | boot with an interactive USB CDC console on stdin/stdout |
| `test`, `ci` | build and run the full verification suite |
| `boards:check` | validate `boards/pico2bsd.yaml` |
| `size` | `arm-none-eabi-size` of the ELF |
| `ui` | run `rp2350sim-ui --board pico2bsd --tab console --watch` |
| `ui:snapshot` | render a headless UI frame to `build/ui-console.png` (uses `xvfb-run` without a display) |

`task ui UI_FLAGS="--tab wifi --turbo"` passes extra flags to `rp2350sim-ui`;
set `RP2350SIM_BOARDS` via the task automatically.

## Repository layout

```
CMakeLists.txt             Pico SDK build; FreeBSD libkern static library
lwipopts.h                 lwIP NO_SYS poll configuration
build.sh, run.sh           build and rp2350sim boot helpers
boards/pico2bsd.yaml       rp2350sim board: RP2350A, 4 MB flash, CYW43439 AP
scripts/test_net.py        end-to-end console/Wi-Fi/network test with host HTTP server

src/                       port kernel and drivers
  main.c                   boot, USB wait, auto-join, event loop
  kernel.c/.h              banner, dmesg ring, identity, hostname, reset
  shell.c/.h               USB CDC line editor and command shell
  wifi.c/.h                cyw43 bring-up, scan, join, link status
  net.c/.h                 lwIP config, DNS, HTTP/1.0 TCP client, ICMP ping
  freebsd_libkern.h        fbsd_* prototypes for the FreeBSD libkern objects

sys/arm/rp2350/            FreeBSD-style machine-dependent layer
  platform.c/.h            CPU/board identity, memory, reset
sys/conf/PICO2BSD          FreeBSD-style kernel config description
files.rp2350               source list for the port

vendor/freebsd/            FreeBSD 15.2-RELEASE sys/libkern subset (unmodified)
compat/sys/                minimal FreeBSD headers used to compile libkern
```

### Architecture

1. Pico SDK boot stage 2 and runtime bring up clocks, XOSC, flash XIP and the
   USB CDC stdio stack.
2. `kernel_init()` prints the FreeBSD/RP2350 banner and fills the dmesg ring.
3. `wifi_hw_init()` initializes the CYW43439 over Pico SDK's PIO/DMA gSPI
   driver, enables station mode and reads the MAC. lwIP is initialized by
   `cyw43_arch_init()`.
4. The optional compile-time SSID joins the AP and lwIP DHCP obtains an
   address; otherwise the shell is available immediately.
5. The main loop services cyw43/lwIP (`cyw43_arch_poll()`) and the USB CDC
   shell (`getchar_timeout_us()`).

FreeBSD code actually compiled into the image: `sys/libkern` `strlen`,
`strnlen`, `strlcpy`, `strlcat`, `strcmp`, `strncmp`, `strcpy`, `strncpy`,
`strchr`, `strrchr`, `strstr`, `strsep`, `strspn`, `strcspn`, `memchr`,
`memcmp`, `memset` and `ffs` from FreeBSD 15.2-RELEASE. They are linked under
an `fbsd_` prefix to avoid newlib symbol clashes and are used by the shell.

### Bugs/gaps found in the simulator path

The Pico SDK CYW43 driver required a small simulator detail to pass DHCP:
lwIP 2.2.1 enables address-conflict detection by default; the virtual AP does
not answer the probe ARP for the address it leases. The port sets
`LWIP_DHCP_DOES_ACD_CHECK=0` in `lwipopts.h`. Wi-Fi association, DHCP offer/ACK,
DNS, ICMP and TCP all work through `rp2350sim`'s CYW43439 model.

## Scope and limitations

- This is a **minimal FreeBSD-derived kernel port**, not the full FreeBSD
  kernel. It does not implement FreeBSD processes, virtual memory, `sys/`
  filesystems, or the FreeBSD userland. The FreeBSD identity, kernel API style
  and the real FreeBSD `libkern` code are in place; the Cortex-M33-specific
  `sys/arm/` machine-dependent layer and drivers are new code under BSD-2-Clause.
- No MMU: the RP2350 has an MPU only. Memory protection is not yet configured;
  all code runs privileged in one address space (like the bring-up stages of
  the RP2350 Linux ports).
- Flash storage, persistent configuration, AP mode, TLS and IPv6 are not
  implemented. IPv4 Wi-Fi station mode with DHCP, DNS, ICMP and TCP is.
- PSRAM is not used; the port fits in the RP2350's internal 520 KiB SRAM.
- The radio firmware and CYW43 driver are licensed for Raspberry Pi devices
  only (`NOTICE`).
- Builds target `PICO_BOARD=pico2_w`. A non-wireless Pico 2 build would need a
  stub radio backend; the RP2350B Plus-W pin mapping is not wired in.

## Test transcript and logs

- `build/test_net.log` — console transcript from `scripts/test_net.py`
- `build/test_net.stderr.log` — simulator diagnostics (join, DHCP, NAT flows)
