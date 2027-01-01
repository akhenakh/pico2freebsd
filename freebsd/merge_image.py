#!/usr/bin/env python3
"""Merge a Pico SDK image and the FreeBSD kernel linked behind it
(high flash/high SRAM) into one simulator-loadable ELF32 image."""
import struct
import sys
from elftools.elf.elffile import ELFFile

def load(path):
    data = open(path, "rb").read()
    with open(path, "rb") as f:
        elf = ELFFile(f)
        segs = []
        for ph in elf.iter_segments():
            if ph["p_type"] != "PT_LOAD" or ph["p_filesz"] == 0:
                continue
            off = ph["p_offset"]
            segs.append((ph["p_paddr"], ph["p_vaddr"],
                         data[off:off + ph["p_filesz"]]))
        return segs, elf.header["e_entry"]

def main():
    if len(sys.argv) != 4:
        raise SystemExit(f"usage: {sys.argv[0]} PICO.elf FREEBSD.elf OUT.elf")
    pseg, entry = load(sys.argv[1])
    fseg, _ = load(sys.argv[2])
    segs = []
    for paddr, vaddr, buf in pseg + fseg:
        start, end = paddr, paddr + len(buf)
        for a2, v2, b2 in segs:
            if start < a2 + len(b2) and a2 < end:
                raise SystemExit(f"overlapping segments {start:#x} and {a2:#x}")
        segs.append((paddr, vaddr, buf))
    segs.sort(key=lambda s: s[0])

    phoff = 52
    phentsize = 32
    phnum = len(segs)
    off = (phoff + phentsize * phnum + 0xfff) & ~0xfff
    phdrs = []
    payload = bytearray()
    for paddr, vaddr, buf in segs:
        phdrs.append(struct.pack("<IIIIIIII", 1, off, vaddr, paddr,
                                 len(buf), len(buf), 7, 0x1000))
        payload += buf
        pad = (-len(buf)) & 0xfff
        payload += b"\x00" * pad
        off += len(buf) + pad
    e_ident = b"\x7fELF\x01\x01\x01" + b"\x00" * 9
    ehdr = e_ident + struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, entry,
                                 phoff, 0, 0x05000000, 52, phentsize,
                                 phnum, 0, 0, 0)
    with open(sys.argv[3], "wb") as f:
        f.write(ehdr)
        f.write(b"".join(phdrs))
        # Pad from current position to first segment offset.
        cur = phoff + phentsize * phnum
        f.write(b"\x00" * (off - len(payload) - cur))
        f.write(payload)

if __name__ == "__main__":
    main()
