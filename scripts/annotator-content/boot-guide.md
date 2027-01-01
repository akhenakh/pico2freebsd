# Pico2BSD annotation guide

Pico2BSD is an experimental FreeBSD 15.2-RELEASE port to the Raspberry Pi
RP2350 (Cortex-M33). The FreeBSD kernel runs on core 0; a Pico SDK core-1
program drives the CYW43439 2.4 GHz Wi-Fi radio as a raw Ethernet bridge into
FreeBSD's imported ethernet/ARP/LLTABLE/route/netinet stack. The port has no
MMU: VM/UMA allocate SRAM pages, VFS uses an in-memory ramfs, userland runs
unprivileged on PSP under PMSAv8 MPU regions, and console I/O uses UART0
before USB CDC ACM enumeration and USB CDC afterwards. Hardware constraints
worth calling out in annotations: only ~64 4 KiB VM pages exist, kthread
stacks are 4 KiB, the port only supports two hardware boards (Pico 2 W and
Waveshare RP2350B-Plus-W), and all port glue lives under src/ and freebsd/.
The upstream FreeBSD files compiled unmodified from the external 15.2 tree are
not in this source root; annotations should link to other port files by their
full repository paths (for example freebsd/sys/arm/rp2350/vfs.c) and may name
upstream FreeBSD subsystems/functions without inventing identifiers.
