# rp2350sim ↔ real hardware handoff

This file collects the differences between [rp2350sim](https://github.com/akhenakh/rp2350sim)
and real RP2350 hardware encountered while bringing up Pico2BSD (FreeBSD 15.2
on the Waveshare RP2350B-Plus-W, RP2350B + CYW43439 on GP36–GP39). The goal is
to turn these into upstream rp2350sim fixes so the next firmware relying on
simulator test results does not fail on the board.

References below point at the pinned rp2350sim snapshot
`49d9d917016c3e1f65fe7e255e32a28b6ca61125` (the ref used by
`scripts/build_wasm_dist.sh`). Pico2BSD workaround commit hashes refer to this
repository. Items that are simulator/UI issues rather than hardware mismatches
are collected separately at the end.

## Summary

| # | Area | What real hardware did | Why rp2350sim missed it | Pico2BSD workaround |
|---|---|---|---|---|
| 1 | PL011 UART TX | First long `printf` stalled on `UARTFR.TXFF` with PRIMASK=1 before USB IRQ could run; host saw `device descriptor read/64, error -110` | `uart.go` always reports TX FIFO empty and completes TX instantly; baud/line-control writes are not modelled | Configure IBRD/FBRD/LCR_H (115200 8N1/FIFO); bounded TX wait polling USB; enable interrupts early (`dabeae1`, `4ead57b`) |
| 2 | USB CDC OUT buffers | Bulk OUT delivered `rx=0` until EP2 OUT (and EP0 OUT) buffer control carried receive capacity + `LAST` | `epOutReady()` checks only `AVAIL && !FULL`; `sendOUT()` ignores armed `LEN`/`LAST` | Write `64 \| LAST` on EP2 OUT, `LAST` (+ cap on data stage) on EP0 OUT (`a44c0d2`) |
| 3 | USB `BUF_CTRL.SEL` and arming timing | USB enumeration/CDC did not work reliably until every buffer-control write included `SEL` and the clear-AVAIL → wait → write sequence used a real gap | `selectedBuffer()` uses private state; `writeDPRAM` only looks at old SEL; no 12-cycle interlock modelled | Always OR `USB_BUF_CTRL_SEL`, 32-NOP gap, `dsb` (`3bd026b`, `73e5c79`) |
| 4 | USB reset completion | Firmware must wait for `RESETS.RESET_DONE.USBCTRL` after releasing reset | `newResets()` returns `DONE = ~RESET` combinationally, so reset completes in zero time | Poll `RESETS[0x08]` for bit 28 before touching USB (`3bd026b`) |
| 5 | USB host DTR / tty open | Host can enumerate with DTR deasserted and only later open the tty; boot output must be buffered until DTR is asserted | Emulated host sends `SET_CONTROL_LINE_STATE` DTR\|RTS during enumeration and never models a closed tty | Buffer console output in an 8 KiB TX ring until DTR (`1490409`) |
| 6 | USB IRQ responsiveness | Host needs SETUP/buffer events serviced promptly even while firmware busy-waits; without USBCTRL IRQ/early interrupts enumeration could fail or fault output was invisible | Emulated USB host state machine advances every chip cycle regardless of NVIC/INTE/PRIMASK | Enable NVIC IRQ 14, early `cpsie i`, poll USB in fault loop (`3bd026b`, `4ead57b`) |
| 7 | Bootrom `flash_op` addresses | `flash_op` with address `0x3fe000` (below `XIP_BASE`) failed; runtime address `0x10000000 + offset` + ASPACE runtime bit worked | `stubFlashOp()` treats no-translation `addr` as a raw array offset and accepts addresses below `XIP_BASE` | Use runtime address `0x10000000 + offset` and flags bit 0 (`0dd8427`) |
| 8 | Bootrom `BOOTROM_LOCK_FLASH_OP` | Flash erase/program requires boot lock 1 (`BOOTRAM+0x810`), else `BOOTROM_ERROR_LOCK_REQUIRED` (-19) | `stubFlashOp()` never checks the BOOTRAM lock state even though lock registers exist | Acquire/hold lock 1 across ROM call, mask PRIMASK, release (`0dd8427`) |
| 9 | Flash XIP direct mode / core 1 | During erase/program, XIP is in direct mode and any core executing from flash gets bus errors; core 1 must be parked in SRAM | Simulator maps flash directly and keeps executing both cores from flash | Park core 1 in RAM-resident loop via `rb_shared.flash_req/flash_ack` (`0dd8427`) |
| 10 | CYW43439 association | Real join is asynchronous (seconds), password/2.4 GHz matter, and failures surface as `NONET`/`BADAUTH`; `cyw43_wifi_link_status()` reports `JOIN` before association | Virtual AP checks SSID only (password advisory), sets `linkUp` immediately, queues all success events with the `SET_SSID` response | Wait for rawbridge `link_up`, poll/retry join state machine, log status (`d9204b9`, `6da0fd7`) |
| 11 | NTP / DHCP environment | Real LAN has no NTP responder on the gateway and a non-`10.0.2.15` DHCP lease; selftest must log timeout and continue | Simulator always answers NTP on the virtual gateway and uses fixed `10.0.2.15`/`10.0.2.2` defaults; firmware logs assumed them | Log actual DHCP gateway/IP at runtime; treat empty NTP reply as timeout (`0dd8427`) |
| 12 | Pico SDK alarm pool after handoff | After core 0 enters FreeBSD, the SDK default alarm pool/IRQ is gone; `cyw43_delay_*` and `sleep_*` on core 1 must not use it | Simulator's time model does not model per-core alarm-pool ownership/IRQ loss | Linker-wrap `sleep_ms`, `cyw43_delay_ms/us` to busy-wait after `rb_shared.ready` (`6da0fd7`) |

## Suggested upstream order

1. **PL011 TX FIFO/backpressure + baud registers** — test: firmware that writes
   many bytes without configuring baud eventually sees `TXFF`; configured
   115200 drains at the expected virtual rate.
2. **USB OUT buffer `LEN`/`LAST` validation** and **`BUF_CTRL.SEL` / 12-cycle
   arming / `RESET_DONE` timing** — tests: zero-length/no-`LAST` OUT arm receives
   nothing; missing `SEL` does not arm; reset done transitions after a delay.
3. **Bootrom `flash_op` address-range, translation, lock and XIP-direct-mode
   checks** — test: address below `XIP_BASE` returns invalid address; erase
   without lock 1 returns `BOOTROM_ERROR_LOCK_REQUIRED`; XIP fetch during
   erase/program faults.
4. **CYW43439 configurable association delay/failure/password/band** — test:
   password failure -> `BADAUTH`, wrong SSID/5 GHz -> `NONET` after timeout,
   delayed `LINK` event.
5. **Configurable host DTR open and NTP responder disable** — test: boot log is
   not delivered before DTR; NTP query times out with responder disabled.
6. **Upstream UI/test-harness fixes** — `SendUSBInput` + transport-selectable
   `-input`, `WantKeyboard()` in the console panel, CR-safe console display
   sanitization, and configurable browser demo paths.

## Hardware fidelity gaps

### 1. PL011 UART transmit never backpressures

**Real hardware.** The first long `printf` during early scheduler init stalled
on `UARTFR.TXFF` with interrupts masked (`PRIMASK=1`). Because this happened
inside `rp2350_sched_early_init()` before `USBCTRL_IRQ` and global interrupts
were usable, the USB device never finished enumerating; Linux reported
`device descriptor read/64, error -110`. The port had enabled UART TX/RX but
never programmed `UARTIBRD`/`UARTFBRD` or `UARTLCR_H` (needed `81/24`,
8N1 + FIFO enabled at 115200 from the 150 MHz `clk_peri`). Fixing UART and
bounding the TX wait let enumeration succeed.

**Why the simulator missed it.** `internal/rp2350/uart.go` only models the
receive FIFO. In `UARTFR` (`uart.go:142-154`) it always returns `TXFE` and
never sets `TXFF`; `UARTDR` writes (`uart.go:190-195`) call `OnByte`
synchronously; `updateInterruptsLocked` (`uart.go:316-319`) has the comment
“TX completes instantaneously, so the TX FIFO is always empty”; and the
`writeFn` switch (`uart.go:190-233`) handles `UARTLCR_H`/`UARTCR`/`UARTIMSC`
but ignores `UARTIBRD`/`UARTFBRD` entirely. A firmware that never configures
baud/line control and loops on `TXFF` works in rp2350sim.

**Suggested rp2350sim change.** Model the PL011 TX path: store
`UARTIBRD`/`UARTFBRD`/`UARTLCR_H`/`UARTCR`; maintain a TX FIFO (depth 32
when FEN, else 1) that drains over virtual cycles at the configured baud;
drive `UARTFR.TXFF` when full and `TXFE` only when empty; if `UARTEN` is off
or the UART is unconfigured, behave like the hardware (backpressure/stall) or
at least warn/diagnose. Existing simple polling drivers still work when they
actually configure the UART; firmware that skips configuration will now hang
or warn the same way hardware does. Keep an opt-out if some existing simulator
test deliberately skips UART setup.

### 2. USB device OUT buffer ignores `LEN` and `LAST`

**Real hardware.** EP2 bulk OUT was armed with length `0` and no
`USB_BUF_CTRL_LAST`. The host wrote bytes, but the device received `rx=0`
(no completion with data). Setting the OUT buffer control to include the
receive capacity (`64`) and `LAST` fixed bulk OUT. EP0 OUT data/status stages
needed the same treatment.

**Why the simulator missed it.** `internal/rp2350/usb.go`:
- `epOutReady()` (`404-409`) returns true whenever `AVAIL` is set and `FULL`
  is clear; it never checks the armed `LEN` field or `LAST`.
- `sendOUT()` (`1420-1438`) truncates to 64 bytes, writes data, always sets
  `FULL`, and completes the buffer; it ignores the armed length/`LAST`.
- EP0 OUT paths in `pollControl()` (`978-984`, `1041-1049`) have the same
  `AVAIL && !FULL` test and write `FULL` regardless of programmed `LEN`/`LAST`.

**Suggested rp2350sim change.** For OUT buffers, require a valid armed buffer:
at minimum `AVAIL && !FULL && LAST` and `armed_len >= packet_len` (or reject/
NAK and leave the packet pending when `LEN == 0` or `LAST` is missing), matching
the behavior observed on hardware. Do the same for EP0 OUT data and status
stages. Add a unit test with a zero-length, no-`LAST` arm that asserts no data
is delivered.

### 3. USB `BUF_CTRL.SEL` and arming timing ignored

**Real hardware.** Even after the polled/IRQ driver was added, USB CDC
enumeration was still unreliable until:
- every write to `USB_DPRAM_EP_BUF_CTRL` in `usb_bufctrl_write()` included
  `USB_BUF_CTRL_SEL` (bit 12), and
- the datasheet §4.1.2.5.1 sequence (write with `AVAIL` cleared, wait at least
  12 cycles, write the armed value) was given a larger gap (32 NOPs) plus
  `dsb`.

**Why the simulator missed it.** `internal/rp2350/usb.go`:
- `selectedBuffer()` (`370-375`) uses the controller-private
  `u.bufSelect` and never derives the selected buffer from the `SEL` bit in
  the value being written.
- `writeDPRAM()` (`633-642`) only inspects `SEL` in the new value to reset
  `bufSelect` for double-buffered endpoints; for single-buffered EP0/EP2 a
  missing `SEL` is invisible.
- There is no timing check between the clear-`AVAIL` write and the publish
  write.

**Suggested rp2350sim change.** Implement the RP2350 buffer-select semantics
directly from `BUF_CTRL.SEL` (write 1 selects buffer 0 / updates selector per
datasheet; TinyUSB sets `SEL` on buffer-0 arm writes), and add a fidelity
check/assertion when `AVAIL` is published without a preceding clear-`AVAIL`
and a 12-cycle gap. This would have caught the missing `SEL` bit and the short
NOP gap.

### 4. USB reset completion is instantaneous

**Real hardware.** After releasing the USBCTRL reset (`RESETS_RESET` clear
bit 28), firmware needed to poll `RESETS_RESET_DONE` bit 28 before touching
USB registers. The first hardware enumeration attempts failed until this wait
was added.

**Why the simulator missed it.** `internal/rp2350/periph.go:80-89` implements
`newResets()` with `RESET_DONE = ^RESET & resetsMask`; writing the reset clear
updates the done register in the same operation. A firmware that never waits
still sees a ready controller.

**Suggested rp2350sim change.** Give peripheral reset release a small
cycle-delayed completion (and hold the peripheral quiescent or ignore writes
until `RESET_DONE` reports ready) so polling code is rewarded and code that
touches a reset peripheral too early fails like hardware. At minimum, make
`RESET_DONE` transition from 0 to 1 over a configurable/virtual-time delay.

### 5. Emulated USB host asserts DTR immediately

**Real hardware.** A host USB controller enumerates the CDC device as soon as
it is attached, but a Linux/tty host may open the CDC ACM port later. Output
sent before the host tty is open (DTR deasserted) was lost, so the boot log
was truncated or missing on hardware. The port now buffers output in an 8 KiB
TX ring and only starts IN transfers after `SET_CONTROL_LINE_STATE` asserts
DTR.

**Why the simulator missed it.** `internal/rp2350/usb.go:781-847`
(`hostEnumerationBase` + `buildTail`) sends
`SET_CONTROL_LINE_STATE` with `DTR | RTS` (`usb.go:829`) as part of normal
enumeration. The simulated host is always “open”; there is no closed-tty state
or configurable delayed DTR. Firmware that drops output before DTR works in
rp2350sim.

**Suggested rp2350sim change.** Separate USB enumeration from host tty open:
default DTR to 0 during enumeration and provide a host/UI/CLI control to
assert DTR when a console client attaches (or a configurable delay option).
This lets firmware test boot-output buffering and replay.

### 6. USB host advances even without firmware IRQ/event servicing

**Real hardware.** Early boot ran with `PRIMASK=1` during scheduler init and
the polled fallback only ran when the console wrote a character. The
controller needs timely servicing of `SETUP_REQ`, `BUS_RESET`, and buffer
completions; without NVIC IRQ 14 + early `cpsie i`, the host timed out
(`device descriptor read/64, error -110`). Also, if firmware faults before USB
is configured, a fault handler that stops servicing USB makes the panic
invisible on a board without a UART adapter.

**Why the simulator missed it.** `internal/rp2350/usb.go:850-887` (`tick`)
advances the host state machine (`usbHostControl`, `usbHostRunning`) every
chip cycle and `pollEndpoints()` every 64 cycles independently of whether the
firmware enabled `USB_INTR.INTE`, enabled NVIC IRQ 14, or left interrupts
masked. Polled firmware with long non-polling stints can still enumerate in
the simulator.

**Suggested rp2350sim change.** Make the emulated host wait for firmware
acknowledgement (e.g. `SETUP_REQ` clear, `BUFF_STATUS` clear) with a bounded
timeout, and fail/report a host timeout when firmware never services events.
This is harder to make bit-exact, so it can be a “strict USB host” mode first.

### 7. `flash_op` accepts out-of-range/no-translation addresses

**Real hardware.** `flash_op` documentation (§5.4.8.9) says `addr` must be in
`XIP_BASE..XIP_BASE+0x1ffffff`; runtime translation bit 0 is required when
passing an XIP runtime address, and storage addresses are still in that
address range. The initial key-store code called `flash_op(erase,
0x3fe000, ...)` with no translation bit; the real bootrom rejected it. Passing
`0x10000000 + 0x3fe000` with flag bit 0 (`CFLASH_ASPACE_VALUE_RUNTIME`)
worked.

**Why the simulator missed it.** `internal/rp2350/bootrom.go:781-828`
(`stubFlashOp`) treats `flags & 1 == 0` as a raw offset and indexes
`c.Flash[addr+i]` directly. `addr = 0x3fe000` therefore erases/programs the
right bytes in the simulator even though hardware rejects the address.

**Suggested rp2350sim change.** Validate `addr` against the RP2350
`XIP_BASE` range and flash device/partition mapping in both no-translation and
runtime-translation modes; do not accept raw offsets below `XIP_BASE`. Check
partition boundaries/permissions similarly to the real bootrom.

### 8. `flash_op` does not enforce `BOOTROM_LOCK_FLASH_OP`

**Real hardware.** The bootrom returns `BOOTROM_ERROR_LOCK_REQUIRED` (-19) if
flash operation lock 1 (`BOOTROM_LOCK_FLASH_OP`, `BOOTRAM + 0x80c + 1*4 =
0x400e0810`) is not held. The key-store code must acquire/own lock 1 around
the ROM call (and mask PRIMASK while doing so).

**Why the simulator missed it.** `internal/rp2350/periph.go:383-439` models
the BOOTRAM lock registers/unclaimed bits, but
`internal/rp2350/bootrom.go:781-828` never checks them before erasing or
programming.

**Suggested rp2350sim change.** Track which lock is held via the existing
BOOTRAM lock state and return `BOOTROM_ERROR_LOCK_REQUIRED` (-19) from
`stubFlashOp` when lock 1 is not claimed by the caller, matching hardware.
Also validate the secure-level bits in `flags` if feasible.

### 9. Flash erase/program does not model XIP direct-mode bus errors

**Real hardware.** During a `flash_op` erase/program the QMI is in direct
mode; any XIP fetch (including the other core executing from flash, or an ISR
in flash) gets a bus error. That is why the port must park core 1 in an
SRAM-resident loop (`core1_flash_park`, `__no_inline_not_in_flash_func`) via
`rb_shared.flash_req/flash_ack` before the flash operation and masks
interrupts around the ROM call.

**Why the simulator missed it.** The emulator maps `c.Flash` directly and has
no “XIP direct mode” state during `stubFlashOp`/flash erase/program; core 1
and any interrupt handler can keep fetching/executing from flash while core 0
erases or programs.

**Suggested rp2350sim change.** During erase/program, mark XIP flash
unavailable and fault (or report a clear diagnostic) on any instruction fetch
from flash, including from the other core. This turns “forgot to park the
other core / ISR executes from flash” into an immediate, debuggable failure.

### 10. CYW43439 association is immediate and password-advisory

**Real hardware.** The CYW43439 is 2.4 GHz-only; association is asynchronous
and takes real time; wrong SSID/password/channel/band produces failure states
such as `CYW43_LINK_NONET` (-2) or `CYW43_LINK_BADAUTH`. `cyw43_wifi_link_status()`
reports `CYW43_LINK_JOIN` immediately when the join request is accepted, not
when the station is associated, so a raw bridge must use the link-up callback.
On hardware the initial bring-up used `cyw43_arch_wifi_connect_timeout_ms()`
and passed in rp2350sim, but failed/timed out on the board until the port
added an async join state machine + rawbridge `link_up` gating + retries.

**Why the simulator missed it.** `internal/devices/cyw43439/cyw43439.go`:
- `Config.Password` is explicitly “currently advisory; the association always
  succeeds” (`cyw43439.go:44-47`).
- `joinRequest()` (`1268-1307`) checks only SSID, sets `d.linkUp = true`
  immediately, and queues `SETSSID`/`AUTH`/`JOIN`/`LINK`/`PSKSUP` events in one
  batch; `handleControl()` (`1051-1058`) drains all scheduled events with the
  control response. There is no association delay or failure timeout.
- Wrong SSID queues only `evSETSSID status 3` (`1289`) rather than a delayed
  `NONET` join failure visible as `CYW43_LINK_NONET` (-2).
- No band/5 GHz rejection model.

**Suggested rp2350sim change.** Add configurable association behavior to the
CYW43439 board/device model: delay between join request and link-up (virtual
time), password validation returning BADAUTH, wrong SSID / 5 GHz-only network
returning NONET after timeout, and optionally a link-loss injection hook.
Keep the fast path as default for speed, or add a `realistic_association` board
option used by hardware-parity tests.

### 11. Virtual AP always provides NTP and fixed network defaults

**Real hardware.** The board was on a normal LAN: DHCP assigned a real subnet
address (e.g. `192.168.160.31`, gateway from DHCP), and the gateway generally
does not answer UDP/123. The port's boot `et0` selftest expects an NTP reply;
on hardware it logs `UDP/NTP reply timeout (gateway has no NTP responder; UDP
send ok)` and continues. Earlier code had hardcoded `10.0.2.15`/`10.0.2.2` in
SSH/ARP log lines, which was only true in rp2350sim.

**Why the simulator missed it.** The rp2350sim virtual AP answers DHCP, ARP
and NTP locally (`internal/devices/cyw43439/net.go`, `net_ntp.go:11-30`) and
its defaults are `10.0.2.15/24`, gateway `10.0.2.2`; the test scripts also
only exercised those defaults.

**Suggested rp2350sim change.** Add a board/network option to disable the
local NTP responder (so timeout behavior is exercised in CI), and make it easy
to configure non-default guest/gateway/DNS addresses in board YAML tests so
firmware cannot hardcode the simulator defaults.

### 12. SDK alarm pool loss after core 0 handoff

**Real hardware.** After `rb_shared.ready` hands core 0 to FreeBSD, the Pico
SDK's default alarm pool/IRQ on core 0 is no longer serviced. Calling
`cyw43_arch_wifi_connect_timeout_ms()` or `sleep_ms()` from core 1 then
blocks/loses events; the port now linker-wraps `sleep_ms`, `cyw43_delay_ms`
and `cyw43_delay_us` to use `__real_cyw43_*` only during initial bring-up and
busy-wait afterwards, and uses `cyw43_arch_wifi_connect_async()` plus its own
state machine.

**Why the simulator missed it.** rp2350sim advances time and peripheral
models without modeling the SDK's per-core alarm-pool IRQ ownership; calling
the synchronous SDK helpers on core 1 after core 0 left the Pico SDK still
progressed in the simulator.

**Suggested rp2350sim change.** Optional fidelity mode: when core 0 is no
longer running Pico SDK / default alarm-pool IRQ is disabled, detect or warn
on core 1 blocking SDK sleep paths (or expose a test hook to arm the pool only
on core 0). This is app-level/SDK-level, lower priority than items 1–10.

## Simulator / UI issues found (not hardware differences)

These came up while making the GitHub Pages Web Demo and console tests work;
Pico2BSD carries them in `scripts/rp2350sim-pico2bsd.patch` and they are good
upstream candidates:

- **Desktop `-input` and UI console send to both UART0 and USB CDC.**
  `internal/sim/machine.go:3893-3916` (`SendInput`/`sendInputLocked`) injects
  into UART0 and queues the same bytes for USB CDC; `cmd/simui/main.go:3859-3892`
  calls it. Firmware whose console reads both paths sees doubled characters.
  Pico2BSD added `Machine.SendUSBInput()` (USB CDC OUT only) and uses it in
  `forwardConsoleInput()`. Suggested upstream: keep `SendInput` for existing
  callers, add `SendUSBInput`, and add a transport selector for CLI `-input`
  (or default to USB when CDC is active).
- **Browser console typing never focused Shirei's hidden text input.**
  `consolePanel()` called `FocusOnClick()` but not `WantKeyboard()`, so in the
  browser `beforeinput` text was not captured and `FrameInput.Text` stayed
  empty. Pico2BSD calls `WantKeyboard()` while the console panel is focused.
- **Shirei v0.11 `ParagraphBidi` panic on CR-only console lines.** Firmware
  emitting `\r\n` (plus an extra CR from the console shell) creates a display
  ring line `\r\r`; `produceShapedSegments` indexes `dirs[1]` with `dirs` length
  1 and panics (`panic: runtime error: index out of range [1] with length 1`).
  Pico2BSD strips `\r` (and NUL) in `updateConsole()` before feeding the display
  ring. Suggested upstream: sanitize or fix bidi fallback for CR-only lines.
- **Browser demo default paths** were updated in the project patch
  (`cmd/simui/web_js.go:157-185`): default board `pico2bsd`, firmware
  `../firmware/pico2bsd.elf`, tab `console`, and keep the CYW43439 model in
  the browser with a local DHCP/ARP/NTP responder. The firmware path assumes
  the demo lives in `dist/demo/` with firmware in `dist/firmware/`; an
  upstream configurable base/firmware directory would make this cleaner.

## Historical / optional

- **Virtual AP did not answer ACD probe ARP for its own leased address**
  (found with an earlier lwIP-based path, since removed): lwIP 2.2.1's DHCP
  address-conflict detection probes the offered address and the virtual AP did
  not answer ARP for its own IP, so the old path set
  `LWIP_DHCP_DOES_ACD_CHECK=0`. Answering ARP for the configured guest address
  would make the simulator behave like a normal AP for stacks with ACD enabled.
