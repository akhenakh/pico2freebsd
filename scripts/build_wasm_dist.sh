#!/bin/bash
# Build the browser rp2350sim UI (Shirei/WASM) into dist/ and bundle the
# final FreeBSD/RP2350 firmware as firmware/pico2bsd.elf.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
src=${RP2350SIM_SRC:-"$root/../rp2350sim"}
ref=${RP2350SIM_REF:-1309313e3340fc359d1ee3cbef52f2ea9e51e709}
fw=${FIRMWARE:-"$root/build/freebsd.elf"}
dist=${DIST_DIR:-"$root/dist"}
work=${WASM_WORK:-"$root/build/wasm-src"}

# Allow the committed firmware in dist/ to be the input when rebuilding wasm.
if [ ! -f "$fw" ] && [ -f "$root/dist/firmware/pico2bsd.elf" ]; then
	fw="$root/dist/firmware/pico2bsd.elf"
fi
if [ ! -f "$fw" ]; then
	echo "firmware not found at $fw (run ./build.sh first or set FIRMWARE=...)" >&2
	exit 1
fi
tmpfw=$(mktemp "${TMPDIR:-/tmp}/pico2bsd-fw.XXXXXX.elf")
cp "$fw" "$tmpfw"
trap 'rm -f "$tmpfw"' EXIT

if [ ! -d "$src" ]; then
	echo "rp2350sim source not found at $src (set RP2350SIM_SRC)" >&2
	exit 1
fi
rm -rf "$work" "$dist"
mkdir -p "$work" "$dist"
# Use a clean source snapshot so the sibling rp2350sim worktree is untouched.
if [ -d "$src/.git" ]; then
	git -C "$src" archive "$ref" | tar -x -C "$work"
else
	cp -a "$src/." "$work"
fi
patch -s -d "$work" -p1 < "$here/rp2350sim-pico2bsd.patch"

(
	cd "$work/cmd/simui"
	go run go.hasen.dev/shirei/cmd/shirei_web -webcompiler=go -o "$dist" .
)
cp "$work/tools/webframe.js" "$dist/webframe.js"
python3 - "$dist/index.html" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
s = p.read_text()
s = s.replace("<title>shirei</title>", "<title>FreeBSD/RP2350 (Pico2BSD) — rp2350sim</title>")
if "webframe.js" not in s:
    tag = '<script src="wasm_exec.js"></script>'
    s = s.replace(tag, '<script src="webframe.js"></script>\n  ' + tag, 1)
p.write_text(s)
PY

mkdir -p "$dist/firmware"
cp "$tmpfw" "$dist/firmware/pico2bsd.elf"
chmod 644 "$dist/firmware/pico2bsd.elf"
: > "$dist/.nojekyll"
ls -lh "$dist/index.html" "$dist/main.wasm" "$dist/firmware/pico2bsd.elf"
