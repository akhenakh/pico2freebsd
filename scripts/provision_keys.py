#!/usr/bin/env python3
"""Provision SSH keys into an RP2350 flash image for Pico2BSD.

The kernel key store uses two reserved 4 KiB sectors:
  0x3fe000: /etc/authorized_keys text (slot 0)
  0x3ff000: SSH host private key DER (slot 1)

The host key is generated on the device on first boot if slot 1 is empty.
Use --authorized-key to preload one or more OpenSSH public key lines without
relying on the demo key baked into the firmware.
"""
import argparse
import struct
import sys
from pathlib import Path

MAGIC = 0x50425344  # "PBSD"
SECTOR = 4096
SLOTS = {
    "authorized_keys": 0x3fe000,
    "host_key": 0x3ff000,
}


def parse_size(text):
    t = text.strip().lower()
    mult = 1
    if t.endswith("k"):
        mult, t = 1024, t[:-1]
    elif t.endswith("m"):
        mult, t = 1024 * 1024, t[:-1]
    try:
        return int(t, 0) * mult
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"invalid size: {text}") from exc


def write_slot(image, offset, data):
    limit = SECTOR - 8 - 256
    if len(data) == 0:
        raise SystemExit("cannot provision an empty key")
    if len(data) > limit:
        raise SystemExit(f"key data too large ({len(data)} > {limit} bytes)")
    image[offset:offset + SECTOR] = b"\xff" * SECTOR
    image[offset:offset + 8] = struct.pack("<II", MAGIC, len(data))
    image[offset + 8:offset + 8 + len(data)] = data


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--flash", type=Path, required=True,
                    help="raw flash image to create or update")
    ap.add_argument("--size", type=parse_size, default=None,
                    help="flash size for a new image (default 4M; e.g. 16M)")
    ap.add_argument("--authorized-key", type=Path, action="append", default=[],
                    help="OpenSSH public key file to install (repeatable)")
    ap.add_argument("--host-key", type=Path, default=None,
                    help="optional PKCS#1/PKCS#8 DER host private key")
    ap.add_argument("--clear-host-key", action="store_true",
                    help="erase the persisted host key (forces regeneration)")
    args = ap.parse_args()

    if args.flash.exists():
        image = bytearray(args.flash.read_bytes())
        if args.size is not None and len(image) != args.size:
            raise SystemExit(
                f"{args.flash} is {len(image)} bytes, not {args.size}")
    else:
        size = args.size if args.size is not None else 4 * 1024 * 1024
        image = bytearray(b"\xff" * size)
    if len(image) < SLOTS["host_key"] + SECTOR:
        raise SystemExit("flash image must be at least 4 MiB")

    changed = False
    if args.authorized_key:
        lines = []
        for path in args.authorized_key:
            for line in path.read_text().splitlines():
                line = line.strip()
                if line and not line.startswith("#"):
                    lines.append(line)
        if not lines:
            raise SystemExit("no public key lines found")
        data = ("\n".join(lines) + "\n").encode()
        write_slot(image, SLOTS["authorized_keys"], data)
        print(f"authorized_keys: {len(lines)} key(s), {len(data)} bytes "
              f"at 0x{SLOTS['authorized_keys']:06x}")
        changed = True
    if args.host_key is not None:
        data = args.host_key.read_bytes()
        write_slot(image, SLOTS["host_key"], data)
        print(f"host_key: {len(data)} bytes at 0x{SLOTS['host_key']:06x}")
        changed = True
    if args.clear_host_key:
        off = SLOTS["host_key"]
        image[off:off + SECTOR] = b"\xff" * SECTOR
        print(f"host_key: cleared at 0x{off:06x}")
        changed = True
    if not changed:
        print("nothing to do (pass --authorized-key, --host-key or --clear-host-key)",
              file=sys.stderr)
        return 2
    args.flash.write_bytes(image)
    return 0


if __name__ == "__main__":
    sys.exit(main())
