#!/bin/bash
# Package the flash segments of the merged FreeBSD/RP2350 ELF as an RP2350 UF2.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
elf=${1:-"$root/build/pico2bsd.elf"}
out=${2:-"$root/build/pico2bsd.uf2"}

if [ ! -f "$elf" ]; then
	echo "ELF not found: $elf (run ./build.sh first)" >&2
	exit 1
fi
if ! command -v picotool >/dev/null 2>&1; then
	echo "picotool not found; install picotool to build UF2 images" >&2
	exit 1
fi
tmp=$(mktemp "${TMPDIR:-/tmp}/pico2bsd-flash.XXXXXX.bin")
trap 'rm -f "$tmp"' EXIT
python3 - "$elf" "$tmp" <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
if data[:4] != b"\x7fELF" or data[4] != 1:
    sys.exit("not an ELF32 image")
phoff, = struct.unpack_from("<I", data, 28)
phentsize, phnum = struct.unpack_from("<HH", data, 42)
segs = []
for i in range(phnum):
    fields = struct.unpack_from("<IIIIIIII", data, phoff + i * phentsize)
    p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = fields
    if p_type != 1 or p_filesz == 0:
        continue
    if not (0x10000000 <= p_paddr < 0x11000000):
        continue
    segs.append((p_paddr, data[p_offset:p_offset + p_filesz]))
if not segs:
    sys.exit("no flash PT_LOAD segments found")
base = min(a for a, _ in segs)
end = max(a + len(b) for a, b in segs)
image = bytearray(b"\xff" * (end - base))
for addr, blob in segs:
    image[addr - base:addr - base + len(blob)] = blob
open(sys.argv[2], "wb").write(image)
print(f"flash image: 0x{base:08x}..0x{end:08x} ({len(image)} bytes)")
PY
picotool uf2 convert "$tmp" -t bin -o 0x10000000 -t uf2 "$out" --platform rp2350
ls -lh "$out"
