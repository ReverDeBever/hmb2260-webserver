#!/bin/sh
# Runs on the box (or the emulated one): is the terminal on the screen, and does it scroll well?
# Prints one word per check, all at the end: what a command prints appears on the screen too.
info() { hdmi-test info | sed -n "s/$1/\\1/p"; }
shot() { # file: what the display reads now
	w=$(info 'picture  *\([0-9]*\)x.*') h=$(info 'picture  *[0-9]*x\([0-9]*\),.*')
	dd if=/dev/fb0 bs=$((w * 4)) skip=$(info 'shown from line \([0-9]*\) .*') count=$h of=$1 2> /dev/null
}
sum() { md5sum < $1 | cut -d' ' -f1; }
used() { tr -d '\000' < $1 | wc -c; }
say() { printf '%s' "$*" > /dev/tty1; }

[ "${1:-}" = shot ] && { shot "$2"; exit; }

exec 3>&1 > /tmp/results
hdmi-test terminal || echo no-terminal
printf '\033c\033[?25l' > /dev/tty1                 # empty, and no blinking cursor
shot /tmp/s0; [ "$(used /tmp/s0)" = 0 ] && echo empty || echo not-empty
echo "on $((40 + 2)) screen" > /dev/tty1
grep -q '^on 42 screen  ' /dev/vcs1 && echo text || echo no-text
shot /tmp/s1; [ "$(used /tmp/s1)" -gt 500 ] && echo drawn || echo not-drawn

i=0; while [ $i -lt 700 ]; do i=$((i + 1)); echo "line $i $((i * i)) abcdefghijklmnopqrstuvwxyz"; done > /tmp/lines
cat /tmp/lines > /dev/tty1
shot /tmp/s2; from=$(info 'shown from line \([0-9]*\) .*')
[ "$from" -gt 0 ] && echo scrolled || echo not-scrolled
hdmi-test terminal; shot /tmp/s3                    # draws everything again, from line 0
[ "$(sum /tmp/s2)" = "$(sum /tmp/s3)" ] && [ "$(used /tmp/s2)" -gt 5000 ] && echo same || echo different

hdmi-test draw red > /dev/null; say hidden; shot /tmp/s4
[ "$(head -c 400 /tmp/s4 | hexdump -v -e '1/4 "%06x\n"' | sort -u)" = ff0000 ] && echo picture || echo damaged
hdmi-test terminal; grep -q hidden /dev/vcs1 && echo back || echo not-back
shot /tmp/s5; [ "$(head -c 4 /tmp/s5 | hexdump -e '1/4 "%06x"')" != ff0000 ] && echo cleaned || echo not-cleaned
printf '\033[?25h\n' > /dev/tty1
cat /tmp/results >&3
rm -f /tmp/s? /tmp/lines /tmp/results
