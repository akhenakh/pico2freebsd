# Configure the core-1 pico2bsd_netraw CMake build when needed or when
# WIFI_SSID / WIFI_PASS / ROOT_PASSWORD are set in the environment.
# Sourced by build_final.sh, build_ethernet.sh and build_ssh.sh.

configure_pico_netraw() {
	local root=$1 bdir=$2 board=$3 sdk=$4
	local cache="$bdir/CMakeCache.txt"
	local need=0
	local args

	if [ ! -f "$cache" ] || [ -n "${WIFI_SSID+x}" ] || \
	    [ -n "${WIFI_PASS+x}" ] || [ -n "${ROOT_PASSWORD+x}" ]; then
		need=1
	fi
	if [ "$need" = 0 ]; then
		return 0
	fi
	if [ ! -d "$sdk" ]; then
		echo "Pico SDK not found at $sdk (set PICO_SDK_PATH)" >&2
		return 1
	fi
	args=(-S "$root" -B "$bdir" -G Ninja
	    -DPICO_SDK_PATH="$sdk" -DPICO_BOARD="$board"
	    -DPICO_BOARD_HEADER_DIRS="$root/boards"
	    -DCMAKE_BUILD_TYPE=Release)
	if [ ! -f "$cache" ]; then
		args+=(
		    -DPICO2BSD_WIFI_SSID="${WIFI_SSID-Test Network}"
		    -DPICO2BSD_WIFI_PASS="${WIFI_PASS-secret123}"
		    -DPICO2BSD_ROOT_PASSWORD="${ROOT_PASSWORD-freebsd}")
	else
		[ -n "${WIFI_SSID+x}" ] &&
		    args+=(-DPICO2BSD_WIFI_SSID="$WIFI_SSID")
		[ -n "${WIFI_PASS+x}" ] &&
		    args+=(-DPICO2BSD_WIFI_PASS="$WIFI_PASS")
		[ -n "${ROOT_PASSWORD+x}" ] &&
		    args+=(-DPICO2BSD_ROOT_PASSWORD="$ROOT_PASSWORD")
	fi
	cmake "${args[@]}"
}
