#!/bin/bash
# Build the FreeBSD 15.2-derived RP2350 kernel.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/.." && pwd)
out=${BUILD_DIR:-"$root/build/freebsd-rp2350"}
if [ "${RP2350_NET_SSH:-0}" = 1 ]; then
	RP2350_NET_ETHERNET=1
fi
suffix=${RP_BOARD_SUFFIX:-}
if [ "${RP2350_NET_LOOPBACK:-0}" = 1 ]; then
	elf="$root/build/freebsd-rp2350-loopback$suffix.elf"
elif [ "${RP2350_NET_SSH:-0}" = 1 ]; then
	elf="$root/build/freebsd-rp2350-ssh$suffix.elf"
elif [ "${RP2350_NET_ETHERNET:-0}" = 1 ]; then
	elf="$root/build/freebsd-rp2350-ethernet$suffix.elf"
else
	elf="$root/build/freebsd-rp2350$suffix.elf"
fi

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
	&& awk -f "$SRC/sys/tools/vnode_if.awk" "$SRC/sys/kern/vnode_if.src" -h \
	&& awk -f "$SRC/sys/tools/vnode_if.awk" "$SRC/sys/kern/vnode_if.src" -c)
(cd "$out/obj" \
	&& awk -f "$SRC/sys/tools/makeobjops.awk" "$SRC/sys/kern/device_if.m" -h > device_if.h \
	&& awk -f "$SRC/sys/tools/makeobjops.awk" "$SRC/sys/kern/bus_if.m" -h > bus_if.h)

# Copy the files touched by the RP2350 patch series and apply it there.
cp "$SRC/sys/kern/init_main.c" "$out/src/sys/kern/init_main.c"
cp "$SRC/sys/kern/sched_shim.c" "$out/src/sys/kern/sched_shim.c"
for p in "$here"/patches/*.patch; do
	patch -s -d "$out/src" -p1 < "$p"
done

# Build the flat FreeBSD-ABI Thumb userland image loaded at 0x20078000.
ul_flags=(--target=armv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -mfloat-abi=soft
	-ffreestanding -fno-builtin -nostdlib -O2 -fno-pic -fno-stack-protector)
if [ "${RP2350_NET_LOOPBACK:-0}" = 0 ] && \
    [ "${RP2350_NET_ETHERNET:-0}" = 0 ] && \
    [ "${RP2350_NET_SSH:-0}" = 0 ]; then
	# The standalone base kernel has spare kthread slots: exercise vfork too.
	ul_flags+=(-DRP_TEST_VFORK)
fi
mkdir -p "$out/userland"
clang "${ul_flags[@]}" -c "$here/userland/user.c" -o "$out/userland/user.o"
clang "${ul_flags[@]}" -c "$here/userland/user_syscall.S" -o "$out/userland/user_syscall.o"
ld.lld -T "$here/userland/user.ld" -o "$out/userland/user.elf" \
	"$out/userland/user.o" "$out/userland/user_syscall.o"
arm-none-eabi-objcopy -O binary "$out/userland/user.elf" "$out/userland/user.bin"
clang "${ul_flags[@]}" -c "$here/userland/hello.S" -o "$out/userland/hello.o"
ld.lld -Ttext=0x20078000 -o "$out/userland/hello.elf" "$out/userland/hello.o"
arm-none-eabi-objcopy -O binary "$out/userland/hello.elf" "$out/userland/hello.bin"
python3 "$here/userland/mkelf.py" "$out/userland/hello.bin" \
	"$out/userland/hello.elf32" 0x20078000
cat > "$out/obj/userland_blob.S" <<EOF
	.section .userland, "a"
	.global rp_user_blob_start
	.global rp_user_blob_end
rp_user_blob_start:
	.incbin "$out/userland/user.bin"
rp_user_blob_end:
	.global rp_hello_blob_start
	.global rp_hello_blob_end
rp_hello_blob_start:
	.incbin "$out/userland/hello.elf32"
rp_hello_blob_end:
EOF

CFLAGS=(
	--target=armv8m.main-none-eabi -mcpu=cortex-m33 -mthumb -mfloat-abi=soft
	-ffreestanding -fno-builtin -std=gnu11 -O2 -g -ffunction-sections -fdata-sections
	-D_KERNEL -D__arm__ -DRP2350_INIT_NO_PROC0
	-Wno-everything
	-I"$out/inc" -I"$here/include" -I"$here/include/opt"
	-I"$out/obj"
	-I"$SRC/sys" -I"$SRC/sys/arm/include" -I"$SRC/sys/contrib/ck/include"
)
if [ "${RP2350_NET_LOOPBACK:-0}" = 1 ]; then
	# CK's ARM backend selects CP15 barriers for pre-ARMv7 targets; on
	# Cortex-M33 use GCC/clang C11 atomics so CK emits dmb/ldrex instead.
	CFLAGS+=(-DRP2350_NET_LOOPBACK -DCK_USE_CC_BUILTINS=1)
fi
if [ "${RP2350_NET_ETHERNET:-0}" = 1 ]; then
	# RP2350 has few threads; shrink the imported sleep-queue hash table
	# (default 256 cache-line-aligned chains = 16 KiB).
	CFLAGS+=(-DRP2350_NET_ETHERNET -DCK_USE_CC_BUILTINS=1 -DSC_TABLESIZE=32 -I"$root/src" -I"$root/build/generated")
fi
if [ "${RP2350_NET_SSH:-0}" = 1 ]; then
	sdk=${PICO_SDK_PATH:-/usr/share/pico-sdk}
	mbedtls="$sdk/lib/mbedtls"
	if [ ! -d "$mbedtls/library" ]; then
		echo "mbedTLS not found under $mbedtls" >&2
		exit 1
	fi
	CFLAGS=(-I"$here/include/mbedtls-compat" "${CFLAGS[@]}"
		-DRP2350_NET_SSH -DMBEDTLS_CONFIG_FILE=\"rp2350_mbedtls_config.h\"
		-DPICO2BSD_ROOT_PASSWORD=\"${ROOT_PASSWORD:-freebsd}\"
		-I"$mbedtls/include" -I"$mbedtls/library")
fi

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
for f in kern_malloc subr_pctrie subr_uio kern_mutex kern_rwlock kern_rmlock kern_sx kern_condvar subr_sleepqueue subr_turnstile kern_timeout kern_context subr_lock kern_synch sched_ule kern_switch kern_idle; do
	cc "$SRC/sys/kern/$f.c" "$f"
done
cc "$out/src/sys/kern/sched_shim.c" sched_shim
cc "$out/obj/vnode_if.c" vnode_if
for f in uma_core vm_phys vm_page vm_domainset vm_radix; do
	cc "$SRC/sys/vm/$f.c" "$f"
done
for f in bcd strlen strlcpy strncpy strncmp strdup strsep strcmp memcmp memchr memset strchr strcpy; do
	cc "$SRC/sys/libkern/$f.c" "libkern_$f"
done
cc "$here/sys/arm/rp2350/machdep.c" machdep
cc "$here/sys/arm/rp2350/kernel_stubs.c" kernel_stubs
cc "$here/sys/arm/rp2350/vm_stubs.c" vm_stubs
cc "$here/sys/arm/rp2350/context.S" context
cc "$out/obj/userland_blob.S" userland_blob
cc "$here/sys/arm/rp2350/vfs.c" vfs
cc "$here/sys/arm/rp2350/rp_flash.c" rp_flash
cc "$here/sys/arm/rp2350/trng.c" trng
cc "$here/sys/arm/rp2350/usb_cdc.c" usb_cdc
cc "$here/sys/arm/rp2350/sched.c" sched
if [ "${RP2350_NET_LOOPBACK:-0}" = 1 ] || [ "${RP2350_NET_ETHERNET:-0}" = 1 ]; then
	cc "$here/sys/arm/rp2350/net.c" net
	cc "$here/sys/arm/rp2350/net_stubs.c" net_stubs
	cc "$SRC/sys/net/if_llatbl.c" if_llatbl
	if [ "${RP2350_NET_ETHERNET:-0}" = 1 ]; then
		cc "$here/sys/arm/rp2350/ethernet.c" ethernet
		cc "$here/sys/arm/rp2350/dhcp.c" dhcp
		cc "$here/sys/arm/rp2350/dns.c" dns
		cc "$here/sys/arm/rp2350/shell.c" shell
		cc "$here/sys/arm/rp2350/console_shell.c" console_shell
		cc "$SRC/sys/net/if_ethersubr.c" if_ethersubr
		cc "$SRC/sys/netinet/if_ether.c" if_ether
	fi
	if [ "${RP2350_NET_SSH:-0}" = 1 ]; then
		cc "$here/sys/arm/rp2350/sshd.c" sshd
		cc "$here/sys/arm/rp2350/ssh_auth.c" ssh_auth
		mbedtls_files=(
			aes.c asn1parse.c asn1write.c base64.c bignum.c bignum_core.c
			constant_time.c ctr_drbg.c ecdh.c ecdsa.c ecp.c
			ecp_curves.c hmac_drbg.c md.c md5.c oid.c pk.c
			pk_ecc.c pk_wrap.c pkparse.c pkwrite.c platform.c platform_util.c
			ripemd160.c rsa.c rsa_alt_helpers.c sha1.c sha256.c sha3.c sha512.c
		)
		for f in "${mbedtls_files[@]}"; do
			cc "$mbedtls/library/$f" "mbedtls_$(basename "$f" .c)"
		done
	fi
	net_files=(
		kern/uipc_mbuf.c kern/uipc_mbuf2.c kern/uipc_sockbuf.c
		kern/uipc_domain.c kern/uipc_socket.c kern/kern_mbuf.c
		kern/subr_epoch.c kern/subr_hash.c kern/subr_unit.c
		libkern/jenkins_hash.c libkern/strcat.c libkern/strnlen.c
		libkern/inet_ntoa.c libkern/inet_ntop.c libkern/strstr.c crypto/siphash/siphash.c
		contrib/ck/src/ck_epoch.c
		netinet/in.c netinet/in_proto.c netinet/in_pcb.c netinet/in_rmx.c
		netinet/ip_input.c netinet/ip_output.c netinet/ip_icmp.c
		netinet/ip_id.c netinet/ip_options.c netinet/ip_reass.c
		netinet/raw_ip.c netinet/tcp_input.c netinet/tcp_output.c
		netinet/tcp_subr.c netinet/tcp_timer.c netinet/tcp_usrreq.c
		netinet/tcp_hostcache.c netinet/tcp_reass.c netinet/tcp_sack.c
		netinet/tcp_syncache.c netinet/tcp_ecn.c netinet/tcp_timewait.c
		netinet/udp_usrreq.c netinet/in_mcast.c netinet/igmp.c
		netinet/cc/cc.c netinet/cc/cc_newreno.c
	)
	for f in "${net_files[@]}"; do
		cc "$SRC/sys/$f" "net_$(echo "$f" | tr '/' '_')"
	done
	route_files=(
		net/radix.c net/route.c
		net/route/nhop.c net/route/nhop_ctl.c net/route/nhop_utils.c
		net/route/route_ctl.c net/route/route_helpers.c
		net/route/route_ifaddrs.c net/route/route_rtentry.c
		net/route/route_subscription.c net/route/route_tables.c
		net/route/route_temporal.c
		netinet/in_fib.c
	)
	for f in "${route_files[@]}"; do
		cc "$SRC/sys/$f" "rt_$(echo "$f" | tr '/' '_')"
	done
fi

linker="$here/sys/arm/rp2350/linker.ld"
if [ "${RP2350_NET_LOOPBACK:-0}" = 1 ]; then
	# Standalone loopback image: reuse the full SRAM below userland/stack.
	sed -e 's/ORIGIN = 0x20048000/ORIGIN = 0x20000000/' \
	    -e 's/LENGTH = 0x37000/LENGTH = 0x7f000/' \
	    "$linker" > "$out/linker-loopback.ld"
	linker="$out/linker-loopback.ld"
fi
if [ "${RP2350_NET_ETHERNET:-0}" = 1 ]; then
	# Combined core-1 raw bridge + FreeBSD core 0: core 1 SRAM/heap is
	# reserved below 0x20008000, FreeBSD kernel starts there.
	sed -e 's/ORIGIN = 0x10000000/ORIGIN = 0x10100000/' \
	    -e 's/ORIGIN = 0x20000000, LENGTH = 0x7f000/ORIGIN = 0x20008000, LENGTH = 0x77000/' \
	    "$linker" > "$out/linker-ethernet.ld"
	linker="$out/linker-ethernet.ld"
fi
ld.lld -T "$linker" --gc-sections \
	-o "$elf" "${objs[@]}" \
	"$(arm-none-eabi-gcc -mthumb -mcpu=cortex-m33 -mfloat-abi=soft -print-libgcc-file-name)"

arm-none-eabi-size "$elf"
