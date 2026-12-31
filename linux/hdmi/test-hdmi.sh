# HDMI part of 03-test.sh hdmi. The display hardware is imitated with plain memory, so this
# tests the driver's interface and hdmi-test, and says nothing about a picture on a real screen.
N=60; check "HDMI is off after starting" "$(run 'hdmi-test info | grep -E "output|picture  |pixel" | tr -s " " | tr "\n" "|"; echo')" \
    "HDMI output off|picture 1280x720, 32 bits per pixel, 5120 bytes per line|pixel format XRGB8888 (red bit 16, green 8, blue 0)|"
N=61; check "nothing written before it is asked for" "$(run 'hdmi-test read 106a0890; hdmi-test read 10602 2>&1 | tail -1')" \
    "$(printf '106a0890: 00000000\nhdmi-test: register: Invalid argument')"
N=62; check "HDMI starts and draws" "$(run 'hdmi-test run 2>&1 | grep -cE "read back correctly|output +on"')" 2
check "steps are reported" "$(grep -c 'hmb-hdmi.*\(starting 720p\|HDMI_TX PHY at .* answers\|clocks on\|timing and transmitter\|showing 1280x720\)' $T/vm.log)" 5
check "no forbidden register used" "$(grep -c 'were dropped' $T/vm.log)" 0
N=65; check "registers after start" "$(run 'for r in 106a08d8 106a0868 106a0a84 106a0834 106022a4; do hdmi-test read $r; done')" \
    "$(printf '106a08d8: 006ec500\n106a0868: 00006042\n106a0a84: 00000000\n106a0834: 00000000\n106022a4: 8e0800cf')"
N=74; check "InfoFrame" "$(run 'hdmi-test start; hdmi-test read 106a0c24 5; hdmi-test read 106a08b0; hdmi-test read 106a0c90' | grep '^1')" \
    "$(printf '106a0c24: 000d0282 80a852f1 00000004 00000000\n106a0c34: 00000000\n106a08b0: 00010002\n106a0c90: 00000000')"
N=75; check "screen connected or not" "$(run 'hdmi-test info | grep -c "not connected"; hdmi-test write 106a098c 1 > /dev/null; hdmi-test info | grep -E "screen|refresh" | tr -s " "')" \
    "$(printf '1\nscreen connected\nrefresh no signal measured')"
N=66; check "all patterns" "$(run 'for p in bars rgb gradient shapes red green blue white grey black; do hdmi-test draw $p; done | grep -c "read back correctly"')" 10
# First pixel of each bar, straight from the picture memory
N=67; run 'hdmi-test draw bars' > /dev/null
N=68; check "colours of the bars" "$(run 'for i in 0 1 2 3 4 5 6 7; do dd if=/dev/fb0 bs=4 skip=$((i * 160)) count=1 2>/dev/null | hexdump -e "1/4 \"%06x \""; done; echo')" \
    "ffffff ffff00 00ffff 00ff00 ff00ff ff0000 0000ff 000000 "
N=69; check "picture stays intact" "$(run 'hdmi-test hold 2 | grep -c "Picture memory unchanged for [23] s"')" 1
N=70; check "flash controller out of reach" "$(run 'hdmi-test read 10412800 2>&1 > /dev/null; hdmi-test write 10412804 0 2>&1; hdmi-test write 10404000 0 2>&1' | sort | uniq -c | tr -s ' ')" \
    " 1 hdmi-test: register: Invalid argument
 2 hdmi-test: write: Invalid argument"
N=71; check "1080p refused without enough memory" "$(run 'hdmi-test start 1080p 2>&1 | grep -c "Cannot allocate\|Out of memory"')" 1
N=72; check "missing hardware is reported" "$(run 'echo $((0x106a0834)) > /sys/module/hmb_hdmi/parameters/mock_dead; hdmi-test start > /dev/null 2>&1; echo $?; hdmi-test info | grep -E "output|answer" | tr -s " "; echo 0 > /sys/module/hmb_hdmi/parameters/mock_dead')" \
    "$(printf '1\nHDMI output off\nno answer from 106a0834')"
N=73; check "stop" "$(run 'hdmi-test start; hdmi-test stop; hdmi-test info | grep -c "output  *off"; hdmi-test read 106022a4')" "$(printf '1\n106022a4: 687f0000')"
check "website still works" "$(code $U/)$(code $U/api/status)$(code $U/dashboard)" 200200200
