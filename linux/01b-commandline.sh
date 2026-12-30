#!/bin/bash
# Build the command line for the box: musl (C library) and BusyBox (shell and tools).
# Only needed once, or after changing busybox.config. Run before 02-build.sh.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
HMB="${HMB:-/root/hmb}"
C=$HMB/cli
L=$C/musl
HDR=$HMB/build/hdr/include
export CROSS_COMPILE=mipsel-linux-gnu-
# -march=mips32: the processor does not know the newer "r2" instructions
ARCHF="-EL -mabi=32 -march=mips32 -mfp32 -fno-stack-protector -U_FORTIFY_SOURCE -fno-asynchronous-unwind-tables"

[ -d $HDR ] || make -s -C $HMB/linux-6.12.123 ARCH=mips O=$HMB/build/hdrs INSTALL_HDR_PATH=$HMB/build/hdr headers_install

if [ ! -e $L/bin/musl-gcc ]; then
    (cd $C/musl-1.2.5 &&
        CC=${CROSS_COMPILE}gcc CFLAGS="$ARCHF -Os" ./configure --prefix=$L --syslibdir=$L/lib \
            --target=mipsel-linux-musl --disable-shared --enable-wrapper=gcc &&
        make -s -j"$(nproc)" && make -s install) > $C/musl.log 2>&1 || { tail -20 $C/musl.log; exit 1; }
fi
sed -i 's/REALGCC:-"[^"]*"/REALGCC:-"mipsel-linux-gnu-gcc"/' $L/bin/musl-gcc
$L/bin/musl-gcc $ARCHF -Os -Wall -fno-pic -c -o $C/compat.o "$HERE/compat.c"
rm -f $C/libcompat.a && ${CROSS_COMPILE}ar rcs $C/libcompat.a $C/compat.o

BB=$C/busybox-1.36.1
{
    cat "$HERE/busybox.config"
    echo "CONFIG_EXTRA_CFLAGS=\"$ARCHF -fno-pic -idirafter $HDR\""
    echo "CONFIG_EXTRA_LDFLAGS=\"-no-pie\""
    echo "CONFIG_EXTRA_LDLIBS=\"\""
} > $C/bb.config
mkdir -p $C/bb
MK=(make -s -C $BB O=$C/bb ARCH=mips CROSS_COMPILE=$CROSS_COMPILE CC="$L/bin/musl-gcc" HOSTCC=gcc)
# BusyBox wants bzip2 only to embed its configuration; Python can do that too
mkdir -p $C/bin
printf '#!/usr/bin/python3 -I\nimport bz2, sys\nsys.stdout.buffer.write(bz2.compress(sys.stdin.buffer.read()))\n' > $C/bin/bzip2
chmod +x $C/bin/bzip2
export PATH="$C/bin:$PATH"
# Its allnoconfig ignores presets, so: everything off, then our choices, then the defaults for numbers
{
    "${MK[@]}" allnoconfig
    { cat $C/bb.config
      grep '^# CONFIG_.* is not set' $C/bb/.config
      grep -rhoE '^[[:space:]]*(menu)?config [A-Z0-9_]+' $C/bb $BB --include=Config.in | awk '{print "# CONFIG_" $2 " is not set"}'
    } | awk '{k=$1=="#"?$2:$1; sub(/=.*/,"",k)} !seen[k]++' > $C/bb.preset
    cp $C/bb.preset $C/bb/.config
    { yes "" || true; } | "${MK[@]}" oldconfig
} > $C/bb-config.log 2>&1 || { tail -20 $C/bb-config.log; exit 1; }
grep '=y' "$HERE/busybox.config" | while IFS= read -r want; do
    grep -qxF "$want" $C/bb/.config || echo "WARNING: option not applied: $want"
done
"${MK[@]}" -j"$(nproc)" LDLIBS="m" CFLAGS_busybox="-L$C -Wl,--whole-archive -lcompat -Wl,--no-whole-archive" busybox busybox.links \
    > $C/bb.log 2>&1 || { tail -30 $C/bb.log; exit 1; }

# Refuse a program the box's processor could not run
bad=$(${CROSS_COMPILE}objdump -d $C/bb/busybox_unstripped | awk '
    /^[0-9a-f]+ </ {fn=$2}
    $3 ~ /^(ext|ins|seb|seh|wsbh|rotr|rotrv|mfhc1|mthc1|di|ei|synci|jalr\.hb|jr\.hb|madd\.[sd]|msub\.[sd]|recip.*|rsqrt.*|ldxc1|sdxc1|lwxc1|swxc1)$/ {print fn, $3}' | sort | uniq -c)
[ -z "$bad" ] || { echo "Instructions the box does not have:"; echo "$bad"; exit 1; }
echo "BusyBox: $(stat -c %s $C/bb/busybox) bytes, $(wc -l < $C/bb/busybox.links) commands"
