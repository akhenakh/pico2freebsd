#!/bin/bash
# Build the M5 combined image: Pico SDK core1 network stack + FreeBSD core0.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
sdk=${PICO_SDK_PATH:-/usr/share/pico-sdk}
bdir="$root/build"
pico_elf="$bdir/pico2bsd_net.elf"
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
cmake --build "$bdir" --target pico2bsd_net

addr() {
	arm-none-eabi-nm "$pico_elf" | awk -v s="$1" '$3 == s { print $1 }'
}
mb_shell=$(addr mb_shell_req)
mb_net=$(addr mb_net_req)
net_pub=$(addr net_pub)
if [ -z "$mb_shell" ] || [ -z "$mb_net" ] || [ -z "$net_pub" ]; then
	echo "failed to locate Pico mailbox symbols in $pico_elf" >&2
	exit 1
fi
printf '#define RP_MB_SHELL_ADDR 0x%s\n' "$mb_shell" > "$gen/m5_mailbox_addrs.h"
printf '#define RP_MB_NET_ADDR 0x%s\n' "$mb_net" >> "$gen/m5_mailbox_addrs.h"
printf '#define RP_NET_PUB_ADDR 0x%s\n' "$net_pub" >> "$gen/m5_mailbox_addrs.h"

M5_NET=1 "$here/build.sh"
python3 "$here/merge_m5.py" "$pico_elf" "$bdir/freebsd-rp2350-m5.elf" \
	"$bdir/freebsd-m5.elf"
ls -l "$bdir/freebsd-m5.elf"
