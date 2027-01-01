#!/bin/bash
# Build the final M6d combined image: raw CYW43439 Ethernet core 1 + FreeBSD
# core 0 running the FreeBSD TCP stack and kernel-resident SSH-2 server.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
sdk=${PICO_SDK_PATH:-/usr/share/pico-sdk}
bdir="$root/build"
pico_elf="$bdir/pico2bsd_netraw.elf"
gen="$bdir/generated"
mkdir -p "$gen"

if [ ! -f "$bdir/CMakeCache.txt" ]; then
	if [ ! -d "$sdk" ]; then
		echo "Pico SDK not found at $sdk (set PICO_SDK_PATH)" >&2
		exit 1
	fi
	cmake -S "$root" -B "$bdir" -G Ninja \
		-DPICO_SDK_PATH="$sdk" -DPICO_BOARD="${PICO_BOARD:-pico2_w}" \
		-DCMAKE_BUILD_TYPE=Release \
		-DPICO2BSD_WIFI_SSID="${WIFI_SSID-Test Network}" \
		-DPICO2BSD_WIFI_PASS="${WIFI_PASS-secret123}" \
		-DPICO2BSD_ROOT_PASSWORD="${ROOT_PASSWORD-freebsd}"
fi
cmake --build "$bdir" --target pico2bsd_netraw

addr() {
	arm-none-eabi-nm "$pico_elf" | awk -v s="$1" '$3 == s { print $1 }'
}
rb=$(addr rb_shared)
if [ -z "$rb" ]; then
	echo "failed to locate rb_shared in $pico_elf" >&2
	exit 1
fi
printf '#define RP_M6B_RAW_ADDR 0x%s\n' "$rb" > "$gen/m6b_raw_addrs.h"

ROOT_PASSWORD="${ROOT_PASSWORD:-freebsd}" M6D_NET=1 "$here/build.sh"
python3 "$here/merge_m5.py" "$pico_elf" "$bdir/freebsd-rp2350-m6d.elf" \
	"$bdir/freebsd-m6d.elf"
cp "$bdir/freebsd-m6d.elf" "$bdir/freebsd.elf"
ls -l "$bdir/freebsd.elf" "$bdir/freebsd-m6d.elf"
