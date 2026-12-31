#!/bin/bash
# Tests that need no box: the loader logic on this PC, and the web server booted as
# init on an emulated MIPS32 r1 computer (QEMU Malta) with the same network options.
HERE="$(cd "$(dirname "$0")" && pwd)"
HMB="${HMB:-/root/hmb}"
SRC=$HMB/linux-6.12.123
B=$HMB/build
OUT="$HERE/out"
[ "${1:-}" = backup ] && B=$HMB/build-backup && OUT="$HERE/out-backup"
[ "${1:-}" = hdmi ] && B=$HMB/build-hdmi && OUT="$HERE/out-hdmi"
T=$(mktemp -d)
trap 'kill $VM $HOLD 2>/dev/null; rm -rf $T' EXIT
command -v qemu-system-mipsel > /dev/null ||
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends qemu-system-mips > /root/apt2.log 2>&1

(gcc -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -w -o $T/tl "$HERE/test-loader.c" &&
    ASAN_OPTIONS=detect_leaks=0 $T/tl "$OUT/linux.txt" $B/vmlinux.bin) > $T/loader.log 2>&1 &
LT=$!

# Same options as the box's kernel, with the emulated board and network card swapped in
mkdir -p $B/malta
{
    grep -vE 'BMIPS|BCM|DT_|CMDLINE|BRCMSTB|BROADCOM|MFD_SYSCON|LOCALVERSION' $B/all.config
    printf 'CONFIG_%s=y\n' MIPS_MALTA CPU_MIPS32_R1 PCI PCI_QUIRKS NET_VENDOR_AMD PCNET32
    [ "${1:-}" = backup ] && printf 'CONFIG_HMB_FLASH_RO_MOCK=y\n'
    [ "${1:-}" = hdmi ] && printf 'CONFIG_HMB_HDMI_MOCK=y\n'
} > $B/malta.config
make -s -C $SRC O=$B/malta ARCH=mips CROSS_COMPILE=mipsel-linux-gnu- KCONFIG_ALLCONFIG=$B/malta.config allnoconfig &&
    make -s -C $SRC O=$B/malta ARCH=mips CROSS_COMPILE=mipsel-linux-gnu- -j"$(nproc)" vmlinux || exit 1

mkfifo $T/in
sleep 1000 > $T/in & HOLD=$!
qemu-system-mipsel -M malta -cpu 4Kc -m 256 -vga none -nographic -monitor none -kernel $B/malta/vmlinux \
    -append "console=ttyS0,115200 panic=-1 leasecap=6" -no-reboot \
    -netdev user,id=n,hostfwd=tcp:127.0.0.1:8099-:80 -device pcnet,netdev=n,addr=0b,romfile= < $T/in > $T/vm.log 2>&1 &
VM=$!
for i in $(seq 30); do grep -q 'Website:\|No network\|Kernel panic' $T/vm.log && break; kill -0 $VM 2>/dev/null || { cat $T/vm.log; exit 1; }; sleep 1; done

U=http://127.0.0.1:8099
check() { if [ "$2" = "$3" ]; then echo "PASS: $1"; else echo "FAIL: $1 (got '$2', want '$3')"; fi; }
code() { curl -s -m 5 -o /dev/null -w '%{http_code}' "$@"; }
check "address from DHCP" "$(grep -c 'Website: http://10.0.2.15/' $T/vm.log)" 1
grep -q 'Website:' $T/vm.log || { tail -25 $T/vm.log; exit 1; }
curl -s -m 5 $U/ | cmp - "$HERE/www/index.html" && echo "PASS: index page is byte-identical"
check "content type" "$(curl -s -m 5 -o /dev/null -w '%{content_type}' $U/)" "text/html; charset=utf-8"
check "status is valid JSON" "$(curl -s -m 5 $U/api/status | python3 -c 'import json,sys; d=json.load(sys.stdin); print(d["memTotalKb"]>0 and d["requests"]>0 and d["uptime"]>0)')" True
check "missing file" "$(code $U/nope.html)" 404
check "path traversal" "$(code --path-as-is $U/../init)" 404
check "directory" "$(code $U/api)" 404
check "POST refused" "$(code -d x=1 $U/)" 405
check "HEAD" "$(code -I $U/)" 200
check "very long URL" "$(code $U/$(printf 'a%.0s' {1..1500}))" 404
ok=0; for i in $(seq 40); do [ "$(code $U/)" = 200 ] && ok=$((ok+1)); done
check "40 requests in a row" $ok 40
if [ "${1:-}" = backup ]; then
    K=$(cat "$OUT/token.txt")
    check "wrong code refused" "$(code $U/flash/0000/0/1)" 404
    check "out of range refused" "$(code $U/flash/$K/262144/1)" 404
    python3 "$HERE/backup-flash.py" $U $K $T/bk 1536 && python3 - $T/bk <<'EOF'
import struct, sys
d = open(sys.argv[1] + "/nand.bin", "rb").read(); o = open(sys.argv[1] + "/oob.bin", "rb").read()
ok = d == struct.pack(f"<{len(d) // 4}I", *range(0, len(d), 4)) and len(d) == 1536 * 2048
ok2 = all(struct.unpack(">I", o[s * 16 + w * 4:s * 16 + w * 4 + 4])[0] == ~(s * 512 + w) & 0xffffffff for s in range(1536 * 4) for w in range(4))
u = open(sys.argv[1] + "/unreadable.txt").read()
print("PASS" if ok else "FAIL", ": flash data in the right order")
print("PASS" if ok2 else "FAIL", ": spare areas in the right order")
print("PASS" if u == "page 1024 sector 1\n" else "FAIL", ": unreadable sector reported", repr(u))
EOF
fi
for i in $(seq 8); do grep -q 'Lease renewed' $T/vm.log && break; sleep 1; done
check "address renewed in time" "$(grep -q 'Lease renewed' $T/vm.log && ! grep -q 'no longer' $T/vm.log && echo yes)" yes
check "still reachable after renewal" "$(code $U/)" 200
source "$HERE/test-commandline.sh"
source "$HERE/test-dashboard.sh"
[ "${1:-}" = hdmi ] && source "$HERE/hdmi/test-hdmi.sh"
timeout 3 bash -c "echo reboot > $T/in"; sleep 2.5
check "console command: reboot" "$(grep -c "reboot: Restarting system" $T/vm.log)" 1
wait $LT; cat $T/loader.log
echo "--- end of the emulated boot log"; tail -14 $T/vm.log
