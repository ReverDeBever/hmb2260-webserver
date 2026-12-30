# Part of 03-test.sh: the command line on the serial console of the emulated computer.
# run sends a command and prints what it wrote, using a marker before and after it.
N=0
key() { timeout 3 bash -c "printf '%b' '$1' > $T/in"; }
run() {
    local i; N=$((N + 1))
    printf '%s\n' "echo \"<\"$N; { $1; } 2>&1; echo \"\$?>\"$N" > $T/cmd
    timeout 3 bash -c "cat $T/cmd > $T/in"
    for i in $(seq ${2:-50}); do tr -d '\r' < $T/vm.log | grep -aq "[0-9]>$N\$" && break; sleep 0.2; done
    tr -d '\r' < $T/vm.log | sed -n "/^<$N\$/,/[0-9]>$N\$/p" | sed '1d;$d' | grep -v '^Lease renewed\|^\[ '
}
check "welcome text" "$(grep -c 'Command line ready' $T/vm.log)" 1
check "prompt shows the folder" "$(grep -c '^hmb2260:/root# ' $T/vm.log)" 1
check "command: website" "$(run website)" "Website: http://10.0.2.15/"
N=1; check "pipes and variables" "$(run 'A=box; echo $A $((6 * 7)) | tr a-z A-Z')" "BOX 42"
N=2; check "host name" "$(run 'uname -n; uname -m')" "$(printf 'hmb2260\nmips')"
N=3; check "checksum" "$(run 'sha256sum < /www/index.html')" "$(sha256sum < "$HERE/www/index.html")"
N=4; check "arithmetic with fractions" "$(run "awk 'BEGIN { printf \"%.4f %d %.0f\\n\", 22 / 7, 3e8, -7e12 }'; echo \$((3000000000 * 7))")" "$(printf '3.1429 300000000 -7000000000000\n21000000000')"
N=5; check "tar and gzip" "$(run 'cd /tmp && mkdir x && tar czf a.tgz /www 2>/dev/null; tar xzf a.tgz -C x && diff /www/index.html x/www/index.html && echo same')" same
N=6; run 'echo "made on the box" > /www/new.txt' > /dev/null
check "page made on the command line" "$(curl -s -m 5 $U/new.txt)" "made on the box"
N=7; check "router and name server" "$(run "ip route | awk '/default/ { print \$3 }'; cat /etc/resolv.conf")" "$(printf '10.0.2.2\nnameserver 10.0.2.3')"
N=8; check "ping" "$(run 'ping -c 1 -W 3 10.0.2.2 | grep -c "1 packets received"')" 1
(cd "$HERE/www" && exec python3 -I -m http.server --bind 127.0.0.1 8098 > /dev/null 2>&1) & WEB=$!
sleep 0.5
N=9; check "download with wget" "$(run 'wget -q -O - http://10.0.2.2:8098/index.html | md5sum')" "$(md5sum < "$HERE/www/index.html")"
kill $WEB
N=10; check "no command crashes" "$(run 'for a in $(busybox --list); do case $a in ash|sh) continue;; esac; busybox $a --help > /dev/null 2>&1 < /dev/null; r=$?; [ $r -lt 128 ] || echo "$a $r"; done; echo end' 150)" end
N=11; check "scripts" "$(run 'printf "#!/bin/sh\necho script \$1\n" > /tmp/s; chmod +x /tmp/s; /tmp/s ok')" "script ok"
N=12; echo "INFO: $(run 'ps | wc -l; free | sed -n 2p; df 2>&1 | tail -1; date' | tr '\n' '|')"
N=20; check "waiting takes as long as asked" "$(run 'up() { cut -d. -f1 /proc/uptime; }; a=$(up); sleep 2; b=$(up); timeout 3 cat < /dev/console > /dev/null; c=$(up); [ $((b - a)) -ge 2 ] && [ $((b - a)) -le 3 ] && [ $((c - b)) -ge 3 ] && [ $((c - b)) -le 4 ] && echo right || echo $a $b $c' | tail -1)" right
N=21; check "setting the clock" "$(run 'date -s "2027-01-02 03:04:05" > /dev/null; date "+%F %H:%M"')" "2027-01-02 03:04"
key 'sleep 500; echo ended $((6 * 111))\n'; sleep 1.5
check "a long wait keeps waiting" "$(grep -c 'ended 666' $T/vm.log)" 0
key '\003'; sleep 0.5
N=13; check "Ctrl+C stops a command" "$(run 'echo free again')" "free again"
key 'exit\n'; sleep 2.5
N=14; check "command line returns after exit" "$(run 'echo back')" back
N=15; run 'kill $(pidof init | tr " " "\n" | grep -vx 1)' > /dev/null
for i in $(seq 40); do [ "$(code $U/)" = 200 ] && break; sleep 0.25; done
check "web server restarts after a crash" "$(grep -c 'starting it again' $T/vm.log) $(code $U/)" "1 200"
N=16; run 'fixed-ip 10.0.2.15 10.0.2.2' > /dev/null
before=$(grep -c 'Lease renewed' $T/vm.log); sleep 7
check "fixed address" "$(($(grep -c 'Lease renewed' $T/vm.log) - before)) $(code $U/)" "0 200"
