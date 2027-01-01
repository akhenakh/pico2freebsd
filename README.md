# FreeBSD/RP2350 (Pico2BSD)

A working, bootable **FreeBSD-derived port for the Raspberry Pi Pico 2 W**
(RP2350A, dual Cortex-M33, 520 KiB SRAM, 4 MiB flash, CYW43439 Wi-Fi) running
on [`rp2350sim`](../rp2350sim). It boots to a FreeBSD-style kernel and shell on
the USB CDC console, has a simple in-memory filesystem, runs an SSH-2 server
over Wi-Fi (password auth, exec and interactive shell), and has working Wi-Fi,
DHCP, DNS, ICMP echo and TCP/HTTP.

The port is a no-MMU bare-metal kernel bring-up in the spirit of the RP2350
Linux ports, not a re-host of the complete FreeBSD `sys/` tree: the full
FreeBSD kernel assumes an MMU, supervisor modes and a larger memory footprint.
This tree contributes the booting kernel foundation — FreeBSD 15.2 `libkern`
code, a FreeBSD-style machine-independent core, shell, filesystem, SSH service
and device layer — plus a BSD-licensed network stack, mbedTLS and CYW43439
driver. Like the PicoLinux port, the work is split across both cores: **core 0
runs the OS** (kernel, filesystem, shell, USB console) and **core 1 runs the
network stack** (CYW43439, lwIP, DNS/DHCP/TCP, SSH server). See
[Scope and limitations](#scope-and-limitations).

No GPL code is used. Everything is BSD/MIT/Apache-2.0 permissive; see
`LICENSE` and `NOTICE`.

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
WIFI_SSID="my network" WIFI_PASS="my passphrase" ROOT_PASSWORD=hunter2 ./build.sh
# or, with an empty default build:
WIFI_SSID= WIFI_PASS= ./build.sh
```

The SSH root password defaults to `freebsd` (`ROOT_PASSWORD=... ./build.sh` or
`-DPICO2BSD_ROOT_PASSWORD=...` to change it). `boards/pico2bsd.yaml` forwards
host `127.0.0.1:2222` to guest `10.0.2.15:22` so the simulator can be reached
with a normal OpenSSH client:

```sh
ssh -p 2222 root@127.0.0.1 uname -a          # password: freebsd
ssh -p 2222 -t root@127.0.0.1               # interactive shell
```

On real hardware, copy `build/pico2bsd.uf2` to the board in BOOTSEL mode. The
console is the USB CDC serial port. The radio firmware is loaded from flash by
the driver; the CYW43 driver license restricts use to Raspberry Pi devices (see
`NOTICE`).

## What works

Verified by `scripts/test_net.py` on `rp2350sim`:

```
ok   boot banner
ok   network core boot
ok   uname -a ... ifconfig / wifi scan / wifi join / dhcp
ok   ls / ... cat /etc/motd ... echo > /tmp/note ... mkdir/cd/pwd/rm
ok   ping 10.0.2.2 2
ok   fetch http://app.lan:<port>/hello.txt
ok   fetch http://10.0.2.2:<port>/hello.txt
ok   dmesg
ok   fetch payload complete
ok   ssh exec uname / cat / write
ok   ssh file visible to console
ok   ssh exec nested ping
ok   ssh exec nested fetch
ok   ssh exec exit status
ok   ssh interactive shell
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
pico2bsd: ramfs mounted on / (32 KiB)
pico2bsd: starting network core (core 1: CYW43439 + lwIP + SSH)
wlan0: CYW43439 gSPI MAC 02:11:22:33:44:55
wlan0: joining "Test Network" (WPA2-PSK)
wlan0: link up, ssid "Test Network"
sshd: listening on port 22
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
| `ls [PATH]` | list files and directories |
| `cat FILE...` | print files |
| `cd [DIR]`, `pwd` | change/show working directory |
| `mkdir DIR`, `touch FILE`, `rm PATH` | create/remove filesystem objects |
| `stat PATH`, `df`, `mount` | inode/space/mount information |
| `echo ARGS [> FILE\|>> FILE]` | print or redirect output into a file |
| `hostname [NAME]` | show/set hostname |
| `uptime`, `reboot`, `clear` | kernel/shell utilities |

Arguments with spaces can be quoted, e.g.
`wifi join "Test Network" secret123`.

### Filesystem

The kernel mounts a small ramfs on `/` (`src/fs.c`): 64 inodes, 32 KiB of file
data, directories, path normalization (`.`, `..`, absolute/relative paths),
create/read/append/unlink and shell redirection, pre-populated with `/etc/motd`,
`/etc/passwd`, `/etc/hostname`, `/root/.profile`, `/tmp`, `/bin`, `/var`. It is
shared by the USB console and SSH sessions because both run commands on core 0;
it is in-memory and does not persist across reboot.

### SSH server

`src/ssh.c` runs on the network core and listens on TCP port 22 using lwIP raw
sockets. It implements SSH-2 with `curve25519-sha256` key exchange, a demo
RSA-2048 host key (`rsa-sha2-256` / `rsa-sha2-512`), `aes128-ctr`,
`hmac-sha2-256`, password authentication (`root`), session channels, `pty-req`,
`shell`, `exec` and `window-change`. Commands requested over SSH are executed by
the OS core through a shared-SRAM command mailbox; output and exit status come
back through the mailbox. Network commands issued inside an SSH session (for
example `ping` or `fetch`) are serviced by the network core while it waits for
the OS core, so nested RPC works without deadlock. The host key in
`src/ssh_host_key.h` is a demo key: replace it with your own before exposing a
real board on a network.

## Real FreeBSD kernel port (`freebsd/`)

Alongside this working prototype, `freebsd/` contains the staged port of the
actual FreeBSD 15.2 kernel to Cortex-M33. **Milestones M1–M6d are working**:
real FreeBSD `init_main`/SYSINIT, no-MMU `vm_page`/UMA/malloc, real FreeBSD
mutex/sx/rwlock/sleepqueue/callout and ULE scheduler, a FreeBSD vnode/VOP
ramfs with a flat FreeBSD-ABI Thumb userland, a dual-core M5 image where
FreeBSD runs on core 0 while the existing Pico SDK CYW43439 + lwIP + SSH stack
stays on core 1 behind SRAM mailboxes, an M6a standalone core-0 image with
the real FreeBSD `mbuf`/socket/`netinet` TCP+UDP stack running over `lo0`, and
an M6b dual-core image where core 1 is a raw CYW43439 Ethernet bridge (no
lwIP) and core 0 drives a FreeBSD `et0`/ARP/IP/UDP stack over it, and an
M6c/M6d dual-core image where SSH-2 runs inside the FreeBSD kernel on core 0
over the FreeBSD TCP socket stack and that same raw Ethernet bridge.  M6d is
the final FreeBSD image (`build/freebsd.elf`); the M5 lwIP/SSH core-1 image
remains as the legacy regression target.

```sh
./freebsd/build.sh      # standalone M1-M4 kernel -> build/freebsd-rp2350.elf
./freebsd/run.sh        # rp2350sim UART0 console
./freebsd/test.sh       # build + assert M1-M4 selftests
./freebsd/build_m5.sh   # combined M5 image -> build/freebsd-m5.elf
./freebsd/run_m5.sh     # boot with CYW43439 network core1
./freebsd/test_m5.sh    # build + SSH/VFS/core1-mailbox end-to-end test
M6_NET=1 ./freebsd/build.sh  # standalone M6a FreeBSD lo0 stack
./freebsd/run_m6.sh          # boot M6a on rp2350sim
./freebsd/test_m6.sh         # build + assert M6 TCP/UDP loopback selftest
./freebsd/build_m6b.sh       # raw CYW43439 core1 + FreeBSD core0 -> build/freebsd-m6b.elf
./freebsd/run_m6b.sh         # boot M6b with CYW43439 board
./freebsd/test_m6b.sh        # build + assert raw-Ethernet ARP + UDP/NTP selftest
./freebsd/build_m6c.sh       # kernel SSH + raw core1 -> build/freebsd-m6c.elf
./freebsd/run_m6c.sh         # boot M6c with CYW43439 board
./freebsd/test_m6c.sh        # build + SSH/VFS/et0 end-to-end test
./freebsd/build_m6d.sh       # final M6d image -> build/freebsd.elf
./freebsd/run_m6d.sh         # boot final M6d FreeBSD SSH image
./freebsd/test_m6d.sh        # build + final SSH/VFS/et0 end-to-end test
```

Details, memory layout and limitations are in `freebsd/README.md`. The
existing Pico2BSD image above remains the single-image network/SSH prototype.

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
| `ssh` | connect to a running board's `127.0.0.1:2222` forward (`root`/`freebsd`) |
| `freebsd:build`, `freebsd:run`, `freebsd:test` | real FreeBSD 15.2 kernel M1–M4 target |
| `freebsd:m5:build`, `freebsd:m5:run`, `freebsd:m5:test` | legacy M5 dual-core FreeBSD core0 + Pico SDK lwIP/SSH network core1 |
| `freebsd:m6:build`, `freebsd:m6:run`, `freebsd:m6:test` | M6a standalone FreeBSD mbuf/netinet loopback TCP/UDP selftest |
| `freebsd:m6b:build`, `freebsd:m6b:run`, `freebsd:m6b:test` | M6b raw CYW43439 core 1 + FreeBSD `et0` ARP/UDP over raw Ethernet |
| `freebsd:m6c:build`, `freebsd:m6c:run`, `freebsd:m6c:test` | M6c FreeBSD-kernel SSH + raw CYW43439 core 1 end-to-end |
| `freebsd:m6d:build`, `freebsd:m6d:run`, `freebsd:m6d:test` | final M6d FreeBSD SSH image (`build/freebsd.elf`) |
| `ui` | run `rp2350sim-ui --board pico2bsd --tab console --watch` |
| `ui:snapshot` | render a headless UI frame to `build/ui-console.png` (uses `xvfb-run` without a display) |

`task ui UI_FLAGS="--tab wifi --turbo"` passes extra flags to `rp2350sim-ui`;
set `RP2350SIM_BOARDS` via the task automatically.

## Repository layout

```
CMakeLists.txt             Pico SDK build; FreeBSD libkern static library
lwipopts.h                 lwIP NO_SYS poll configuration
build.sh, run.sh           build and rp2350sim boot helpers
boards/pico2bsd.yaml       rp2350sim board: RP2350A, CYW43439 AP, :2222 -> :22 forward
scripts/test_net.py        end-to-end console/Wi-Fi/network test with host HTTP server

src/                       port kernel and drivers
  main.c                   boot, dual-core launch, core 0/core 1 entry points
  kernel.c/.h              banner, dmesg ring, identity, hostname, reset
  mailbox.c/.h             shared-SRAM inter-core request/reply mailboxes
  fs.c/.h                  in-memory filesystem (ramfs)
  shell.c/.h               USB CDC shell + command executor for SSH RPC
  netcmd.c/.h              network-side command handlers (runs on core 1)
  wifi.c/.h                cyw43 bring-up, scan, join, link status (core 1)
  net.c/.h                 lwIP DNS, HTTP/1.0 TCP client, ICMP ping (core 1)
  ssh.c/.h                 SSH-2 server with exec/interactive sessions
  ssh_host_key.h           demo RSA-2048 host key (PKCS#1 DER)
  netlog.c/.h              network-core log ring dumped by dmesg
  pico2bsd_mbedtls_config.h  mbedTLS config (no platform entropy, no timing/net)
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
2. Core 0 runs `kernel_init()`, mounts the ramfs (`fs_init()`) and starts the
   network core with `multicore_launch_core1_with_stack()`.
3. Core 1 runs `wifi_hw_init()` (CYW43439 over Pico SDK's PIO/DMA gSPI
   driver, lwIP via `cyw43_arch_init()`), joins the AP, obtains DHCP, sets up
   the SSH listener and publishes its identity through `net_pub`.
4. Core 0 finishes boot, prints the network-core log and starts the USB CDC
   shell. Its loop services local input and `mb_shell_req` (SSH shell RPC).
5. Core 1's loop polls lwIP, services `mb_net_req` (network commands sent from
   the OS shell on core 0) and handles SSH sessions. Each SSH command is sent
   to core 0 over `mb_shell_req`, executed by the same shell command executor
   and returned with its exit status. A nested network command from an SSH
   session is serviced by core 1 while it waits for core 0 to finish.
6. Requests and replies cross cores through `struct mb_chan` in shared SRAM
   with DMB/SEV ordering; the network core has a 32 KiB stack in SRAM and the
   OS core keeps the Pico SDK 2 KiB stack.

The simulator board adds a host TCP port forward (`forwards:
["127.0.0.1:2222=10.0.2.15:22"]`), implemented in rp2350sim's CYW43439 model
by dialing the guest through its gVisor stack; see the rp2350sim commit
`cyw43439: add host TCP port forwards`.

FreeBSD code actually compiled into the image: `sys/libkern` `strlen`,
`strnlen`, `strlcpy`, `strlcat`, `strcmp`, `strncmp`, `strcpy`, `strncpy`,
`strchr`, `strrchr`, `strstr`, `strsep`, `strspn`, `strcspn`, `memchr`,
`memcmp`, `memset` and `ffs` from FreeBSD 15.2-RELEASE. They are linked under
an `fbsd_` prefix to avoid newlib symbol clashes and are used by the shell.

## Scope and limitations

- This is a **minimal FreeBSD-derived kernel port**, not the full FreeBSD
  kernel. It implements a kernel core, in-memory filesystem, shell command
  executor, SSH service and network stack, but not FreeBSD processes, VM,
  `sys/` filesystems or the FreeBSD userland. The FreeBSD identity, kernel API
  style and the real FreeBSD `libkern` code are in place; the Cortex-M33 port
  layer and drivers are new code under BSD-2-Clause.
- No MMU: the RP2350 has an MPU only. Memory protection is not yet configured;
  all code runs privileged in one address space (like the bring-up stages of
  the RP2350 Linux ports).
- The ramfs is in-memory only; files do not survive reboot. `exec`/`shell` executes
  shell built-ins, not binaries from the filesystem.
- SSH supports one session at a time, password authentication (`root`), a fixed
  demo RSA host key, `curve25519-sha256`, `rsa-sha2-*`, `aes128-ctr` and
  `hmac-sha2-256`. Public-key auth, SFTP/SCP and port forwarding are not
  implemented.
- Flash storage, persistent configuration, AP mode, TLS and IPv6 are not
  implemented. IPv4 Wi-Fi station mode with DHCP, DNS, ICMP and TCP is.
- PSRAM is not used; the port fits in the RP2350's internal 520 KiB SRAM.
- The radio firmware and CYW43 driver are licensed for Raspberry Pi devices
  only; Mbed TLS is used under Apache-2.0 (`NOTICE`).
- Builds target `PICO_BOARD=pico2_w`. A non-wireless Pico 2 build would need a
  stub radio backend; the RP2350B Plus-W pin mapping is not wired in.

## Test transcript and logs

- `build/test_net.log` — console transcript from `scripts/test_net.py`
- `build/test_net.stderr.log` — simulator diagnostics (join, DHCP, NAT flows)
