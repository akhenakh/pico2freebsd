#!/usr/bin/env python3
"""Wrap a flat Thumb payload in a tiny ELF32 EM_ARM executable.

The image is designed for the RP2350 teaching port, where the kernel has no
MMU and loads PT_LOAD segments directly into flat SRAM.  File layout:
ELF header + one program header + padding + code (offset 0x80).
"""
import struct
import sys

def main():
    if len(sys.argv) != 4:
        sys.exit("usage: mkelf.py input.bin output.elf vaddr")
    blob = open(sys.argv[1], "rb").read()
    vaddr = int(sys.argv[3], 0)
    seg_off = 0x80
    ehdr = struct.pack(
        "<16sHHIIIIIHHHHHH",
        b"\x7fELF\x01\x01\x01" + b"\0" * 9,
        2,          # ET_EXEC
        40,         # EM_ARM
        1,          # EV_CURRENT
        vaddr,      # e_entry
        52,         # e_phoff
        0,          # e_shoff
        0,          # e_flags
        52,         # e_ehsize
        32,         # e_phentsize
        1,          # e_phnum
        0, 0, 0,    # shentsize/shnum/shstrndx
    )
    phdr = struct.pack(
        "<IIIIIIII",
        1,          # PT_LOAD
        seg_off,
        vaddr,
        vaddr,
        len(blob),
        len(blob),
        5,          # PF_R | PF_X
        4,
    )
    image = ehdr + phdr
    image += b"\0" * (seg_off - len(image))
    image += blob
    open(sys.argv[2], "wb").write(image)

if __name__ == "__main__":
    main()
