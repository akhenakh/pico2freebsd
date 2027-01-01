#!/bin/bash
# Build the SSH image: raw CYW43439 Ethernet core 1 + FreeBSD core 0
# running the FreeBSD TCP stack and the kernel-resident SSH-2 server.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
. "$here/pico_netraw_config.sh"
sdk=${PICO_SDK_PATH:-/usr/share/pico-sdk}
bdir="$root/build"
pico_elf="$bdir/pico2bsd_netraw.elf"
gen="$bdir/generated"
mkdir -p "$gen"

configure_pico_netraw "$root" "$bdir" "${PICO_BOARD:-pico2_w}" "$sdk"
cmake --build "$bdir" --target pico2bsd_netraw

addr() {
	arm-none-eabi-nm "$pico_elf" | awk -v s="$1" '$3 == s { print $1 }'
}
rb=$(addr rb_shared)
if [ -z "$rb" ]; then
	echo "failed to locate rb_shared in $pico_elf" >&2
	exit 1
fi
printf '#define RP_RAWBRIDGE_ADDR 0x%s\n' "$rb" > "$gen/rawbridge_addrs.h"

ROOT_PASSWORD="${ROOT_PASSWORD:-freebsd}" RP2350_NET_SSH=1 "$here/build.sh"
python3 "$here/merge_image.py" "$pico_elf" "$bdir/freebsd-rp2350-ssh.elf" \
	"$bdir/freebsd-ssh.elf"
ls -l "$bdir/freebsd-ssh.elf"
