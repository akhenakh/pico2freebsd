#!/bin/sh
# Fetch FreeBSD 15.2-RELEASE src.txz into .cache/15.2-RELEASE/src/usr/src.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
ver=${FREEBSD_VERSION:-15.2-RELEASE}
arch=${FREEBSD_ARCH:-amd64}
dest="$root/.cache/$ver/src"
if [ -d "$dest/usr/src/sys/kern" ]; then
	echo "FreeBSD source already at $dest/usr/src"
	exit 0
fi
mkdir -p "$dest"
url="https://download.freebsd.org/releases/$arch/$ver/src.txz"
echo "Fetching $url"
curl -fL "$url" | tar -xJf - -C "$dest"
echo "Extracted to $dest/usr/src"
