#!/bin/bash
# Download and verify the sources, unpack them and patch the kernel.
# Everything lands in /root/hmb; set HMB=<directory> to use another place.
# Files that are already in $HMB/dl are not downloaded again.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
HMB="${HMB:-/root/hmb}"
mkdir -p "$HMB/dl" "$HMB/cli"
cd "$HMB/dl"

fetch() { # sha256, address
    local f=${2##*/}
    [ -e "$f" ] || curl -fL -o "$f" "$2"
    echo "$1  $f" | sha256sum -c
}
fetch 392e4f76ff9c70efabf4dc6d35ed340934b8b8c58e1c02fe8e19c53d842d37d5 https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.123.tar.xz
fetch a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4 https://musl.libc.org/releases/musl-1.2.5.tar.gz
fetch b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314 https://busybox.net/downloads/busybox-1.36.1.tar.bz2

for dir in "$HMB/linux-6.12.123" "$HMB/cli/musl-1.2.5" "$HMB/cli/busybox-1.36.1"; do
    [ ! -e "$dir" ] || { echo "$dir already exists; remove it first to start over"; exit 1; }
done
XZ_OPT=-T0 tar xJf linux-6.12.123.tar.xz -C "$HMB"
tar xzf musl-1.2.5.tar.gz -C "$HMB/cli"
python3 -I -c 'import sys, tarfile; tarfile.open(sys.argv[1]).extractall(sys.argv[2], filter="data")' busybox-1.36.1.tar.bz2 "$HMB/cli"

cd "$HMB/linux-6.12.123"
for p in "$HERE"/port/*.patch; do patch -p1 < "$p"; done
cp "$HERE"/port/*.dts* arch/mips/boot/dts/brcm/
python3 "$HERE/patch-kernel.py" .
echo "Ready. Next: bash linux/02-build.sh"
