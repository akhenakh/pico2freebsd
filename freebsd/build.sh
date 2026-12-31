#!/bin/bash
# Build the FreeBSD 15.2-derived RP2350 kernel (milestone target).
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
out=${BUILD_DIR:-"$root/build/freebsd-rp2350"}

find_src() {
	if [ -n "${FREEBSD_SRC:-}" ] && [ -d "$FREEBSD_SRC/sys/kern" ]; then
		echo "$FREEBSD_SRC"
		return
	fi
	for candidate in \
		"$root/.cache/15.2-RELEASE/src/usr/src" \
		"$root/../freebsd-src-comment/.cache/15.2-RELEASE/src/usr/src" \
		"$root/../freebsd/.cache/15.2-RELEASE/src/usr/src"; do
		if [ -d "$candidate/sys/kern" ]; then
			echo "$candidate"
			return
		fi
	done
	return 1
}
if ! SRC=$(find_src); then
	echo "FreeBSD 15.2 source not found. Set FREEBSD_SRC=/path/to/usr/src" >&2
	exit 1
fi
echo "FreeBSD source: $SRC"

rm -rf "$out"
mkdir -p "$out"/{obj,opt,src/sys/kern,inc/machine}

# Port header overlay: symlink the stock ARM machine headers, then override
# the files the Cortex-M33 port replaces (currently pcpu.h).
for f in "$SRC"/sys/arm/include/*; do
	ln -sf "$f" "$out/inc/machine/"
done
for f in "$here"/sys/arm/rp2350/include/*; do
	ln -sf "$f" "$out/inc/machine/"
done
ln -sfn "$out/inc/machine" "$out/inc/arm"
cp "$here/include/stdint.h" "$out/inc/stdint.h"
cp "$here"/include/opt/*.h "$out/opt/"

# Generate FreeBSD kernel headers normally produced by the build.
(cd "$out/obj" && awk -f "$SRC/sys/tools/vnode_if.awk" "$SRC/sys/kern/vnode_if.src" -p \
	&& awk -f "$SRC/sys/tools/vnode_if.awk" "$SRC/sys/kern/vnode_if.src" -q \
	&& awk -f "$SRC/sys/tools/vnode_if.awk" "$SRC/sys/kern/vnode_if.src" -h)
(cd "$out/obj" \
	&& awk -f "$SRC/sys/tools/makeobjops.awk" "$SRC/sys/kern/device_if.m" -h > device_if.h \
	&& awk -f "$SRC/sys/tools/makeobjops.awk" "$SRC/sys/kern/bus_if.m" -h > bus_if.h)

# Copy the files touched by the RP2350 patch series and apply it there.
cp "$SRC/sys/kern/init_main.c" "$out/src/sys/kern/init_main.c"
cp "$SRC/sys/kern/sched_shim.c" "$out/src/sys/kern/sched_shim.c"
for p in "$here"/patches/*.patch; do
	patch -s -d "$out/src" -p1 < "$p"
done

CFLAGS=(
	--target=armv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -mfloat-abi=soft
	-ffreestanding -fno-builtin -std=gnu11 -O2 -g -ffunction-sections -fdata-sections
	-D_KERNEL -D__arm__ -DRP2350_M1_NO_PROC0
	-Wno-everything
	-I"$out/inc" -I"$here/include" -I"$here/include/opt"
	-I"$out/obj"
	-I"$SRC/sys" -I"$SRC/sys/arm/include" -I"$SRC/sys/contrib/ck/include"
)

# Generate offset.inc (thread field offsets used by critical_enter/exit).
genflags=()
for a in "${CFLAGS[@]}"; do
	case "$a" in
	-ffunction-sections|-fdata-sections) ;;
	*) genflags+=("$a") ;;
	esac
done
clang "${genflags[@]}" -fcommon -c "$SRC/sys/kern/genoffset.c" -o "$out/obj/genoffset.o"
NM=arm-none-eabi-nm sh "$SRC/sys/kern/genoffset.sh" "$out/obj/genoffset.o" > "$out/obj/offset.inc"

objs=()
cc() {
	local src=$1 name=$2
	clang "${CFLAGS[@]}" -c "$src" -o "$out/obj/$name.o"
	objs+=("$out/obj/$name.o")
}

cc "$here/sys/arm/rp2350/start.S" start
cc "$out/src/sys/kern/init_main.c" init_main
for f in subr_prf subr_sbuf subr_msgbuf; do
	cc "$SRC/sys/kern/$f.c" "$f"
done
for f in kern_malloc subr_pctrie kern_mutex kern_rwlock kern_sx kern_condvar subr_sleepqueue subr_turnstile kern_timeout kern_context subr_lock kern_synch sched_ule kern_switch kern_idle; do
	cc "$SRC/sys/kern/$f.c" "$f"
done
cc "$out/src/sys/kern/sched_shim.c" sched_shim
for f in uma_core vm_phys vm_page vm_domainset vm_radix; do
	cc "$SRC/sys/vm/$f.c" "$f"
done
for f in bcd strlen strlcpy strncpy strdup strsep strcmp memchr memset strchr strcpy; do
	cc "$SRC/sys/libkern/$f.c" "libkern_$f"
done
cc "$here/sys/arm/rp2350/machdep.c" machdep
cc "$here/sys/arm/rp2350/m1_stubs.c" m1_stubs
cc "$here/sys/arm/rp2350/m2_stubs.c" m2_stubs
cc "$here/sys/arm/rp2350/start_m3.S" m3_switch
cc "$here/sys/arm/rp2350/m3_arch.c" m3_arch

ld.lld -T "$here/sys/arm/rp2350/linker.ld" --gc-sections \
	-o "$root/build/freebsd-rp2350.elf" "${objs[@]}" \
	"$(arm-none-eabi-gcc -mthumb -mcpu=cortex-m33 -mfloat-abi=soft -print-libgcc-file-name)"

arm-none-eabi-size "$root/build/freebsd-rp2350.elf"
