#!/bin/bash
# Build the web server, the kernel around it, the RAM loader and the upload files.
# Results go to linux/out. Run after changing anything in linux/www to rebuild the site.
# "02-build.sh backup" and "02-build.sh hdmi" build separate versions, in out-backup and out-hdmi.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
HMB="${HMB:-/root/hmb}"
SRC=$HMB/linux-6.12.123
B=$HMB/build
export ARCH=mips CROSS_COMPILE=mipsel-linux-gnu-
export KBUILD_BUILD_USER=builder KBUILD_BUILD_HOST=hmb2260     # keeps the PC's name out of the kernel
CC=${CROSS_COMPILE}gcc
BB=$HMB/cli/bb             # made by 01b-commandline.sh
[ -e $BB/busybox ] || bash "$(dirname "$0")/01b-commandline.sh"
OUT="$HERE/out"
DEFS=()
EXTRA=
NODES=
FILES=
if [ "${1:-}" = backup ]; then
    # Separate variant with the read-only flash driver and a one-time code for downloading
    B=$HMB/build-backup
    OUT="$HERE/out-backup"
    mkdir -p "$OUT"
    head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$OUT/token.txt"
    DEFS=("-DFLASH_TOKEN=\"$(cat "$OUT/token.txt")\"")
    EXTRA=CONFIG_HMB_FLASH_RO=y
    NODES="nod /dev/flash 0400 0 0 c 10 250"
elif [ "${1:-}" = hdmi ]; then
    # Separate variant with the HDMI test driver and hdmi-test; the ESP32 version stays as it is
    B=$HMB/build-hdmi
    OUT="$HERE/out-hdmi"
    DEFS=('-DSHELL="/bin/hdmi-term"')
    EXTRA=$(cat "$HERE/hdmi/kernel.config")
    python3 "$HERE/hdmi/add-hdmi.py" $SRC
fi
mkdir -p $B "$OUT"
cmp -s "$HERE/flash_ro.c" $SRC/drivers/misc/flash_ro.c || cp "$HERE/flash_ro.c" $SRC/drivers/misc/flash_ro.c

# Our board description replaces the port's; the start-up routine is added once.
DTS=("$HERE/hmb2260.dts")
[ "${1:-}" = hdmi ] && DTS+=("$HERE/hdmi/hdmi.dtsi")
cat "${DTS[@]}" | cmp -s - $SRC/arch/mips/boot/dts/brcm/bcm7429-stb.dts ||
    cat "${DTS[@]}" > $SRC/arch/mips/boot/dts/brcm/bcm7429-stb.dts
python3 "$HERE/add-quirk.py" $SRC/arch/mips/bmips/setup.c

# Web server
[ -d $B/hdr/include ] || make -s -C $SRC O=$B/hdrs INSTALL_HDR_PATH=$B/hdr headers_install
$CC -EL -mabi=32 -march=mips32 -Os -Wall -static -nostdlib -nostdinc -fno-stack-protector \
    -fno-asynchronous-unwind-tables -isystem $B/hdr/include \
    -include $SRC/tools/include/nolibc/nolibc.h "${DEFS[@]}" -o $B/init "$HERE/init.c"
${CROSS_COMPILE}strip $B/init
if [ "${1:-}" = hdmi ]; then
    for p in hdmi-test hdmi-term; do
        $HMB/cli/musl/bin/musl-gcc -EL -mabi=32 -march=mips32 -mfp32 -static -no-pie -fno-pic -Os -Wall -Wextra \
            -U_FORTIFY_SOURCE -fno-stack-protector -idirafter $B/hdr/include -o $B/$p "$HERE/hdmi/$p.c"
        ${CROSS_COMPILE}strip $B/$p
        FILES+="file /bin/$p $B/$p 0755 0 0"$'\n'
    done
    NODES="nod /dev/fb0 0600 0 0 c 29 0
nod /dev/tty1 0600 0 0 c 4 1
nod /dev/vcs1 0600 0 0 c 7 1
nod /dev/ptmx 0666 0 0 c 5 2
dir /dev/pts 0755 0 0"
fi
rm -rf $B/www && cp -r "$HERE/www" $B/www && cp "$HERE/etc/profile" $B/profile
{
    echo "dir /dev 0755 0 0"; echo "nod /dev/console 0600 0 0 c 5 1"; echo "$NODES"
    echo "nod /dev/ttyS0 0600 0 0 c 4 64"; echo "nod /dev/tty 0666 0 0 c 5 0"
    echo "nod /dev/null 0666 0 0 c 1 3"; echo "nod /dev/zero 0666 0 0 c 1 5"
    echo "nod /dev/random 0666 0 0 c 1 8"; echo "nod /dev/urandom 0666 0 0 c 1 9"
    printf 'dir %s 0755 0 0\n' /proc /sys /run /root /mnt /etc /bin /sbin /usr /usr/bin /usr/sbin
    echo "dir /tmp 1777 0 0"
    echo "file /init $B/init 0755 0 0"; echo "file /bin/busybox $BB/busybox 0755 0 0"
    echo "slink /bin/website /init 0755 0 0"; echo "slink /bin/fixed-ip /init 0755 0 0"
    echo "file /etc/profile $B/profile 0644 0 0"; echo "$FILES"
    sed 's#.*#slink & /bin/busybox 0755 0 0#' $BB/busybox.links
    (cd $B/www && find . -type d -printf 'dir /www/%P 0755 0 0\n' | sed 's#/www/ #/www #' &&
     find . -type f -printf "file /www/%P $B/www/%P 0644 0 0\n")
} > $B/initramfs.list

# Kernel
mkdir -p $B/k
{ cat "$HERE/kernel.config"; echo "$EXTRA"; echo "CONFIG_INITRAMFS_SOURCE=\"$B/initramfs.list\""; } > $B/all.config
make -s -C $SRC O=$B/k KCONFIG_ALLCONFIG=$B/all.config allnoconfig
while IFS= read -r want; do
    grep -qxF "$want" $B/k/.config || echo "WARNING: option not applied: $want"
done < $B/all.config
make -s -C $SRC O=$B/k -j"$(nproc)" vmlinux

# RAM loader
$CC -EL -mabi=32 -march=mips32 -msoft-float -Os -Wall -ffreestanding -fno-builtin -fno-pic -mno-abicalls -G0 \
    -fno-stack-protector -fno-asynchronous-unwind-tables -nostdlib -static \
    -Wl,-T,"$HERE/loader.lds",--build-id=none -o $B/loader.elf "$HERE/loader.c"

# The website version is also stored in the ESP32 auto-start sketch
PAYLOAD=()
[ "$OUT" = "$HERE/out" ] && mkdir -p "$HERE/../HMB2260_AutoStart" && PAYLOAD=("$HERE/../HMB2260_AutoStart/payload.h")
python3 "$HERE/package.py" $B "$OUT" "${PAYLOAD[@]}"
