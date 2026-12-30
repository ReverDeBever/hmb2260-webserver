# Part of 03-test.sh: the measurements behind the dashboard, checked under real load.
N=100
ask() { curl -s -m 5 "$U$1" | python3 -c "import json,sys; d=json.load(sys.stdin); s=d; print($2)" 2>&1 | tail -1; }
for f in dashboard.html dashboard.css dashboard.js; do
    curl -s -m 5 $U/$f | cmp - "$HERE/www/$f" && echo "PASS: $f is byte-identical"
done
check "/dashboard opens dashboard.html" "$(curl -s -m 5 -w '%{http_code} %{content_type}' -o /dev/null $U/dashboard)" "200 text/html; charset=utf-8"
check "script type" "$(curl -s -m 5 -w '%{content_type}' -o /dev/null $U/dashboard.js)" "text/javascript"
check "values of version 1.0 still there" "$(ask /api/status 'all(type(d[k]) is int for k in ("uptime","memTotalKb","memFreeKb","requests"))')" True
check "memory adds up" "$(ask /api/status 'd["memory"]["usedKb"]+d["memory"]["availableKb"]==d["memory"]["totalKb"]==d["memTotalKb"] and 0<d["memory"]["usedPercent"]<20')" True
check "network values" "$(ask /api/status '[(i["ip"],i["netmask"],i["state"],i["mac"]==i["mac"].lower() and len(i["mac"]),i["mtu"],i["rxBytes"]>0) for i in d["network"]["interfaces"] if i["name"]=="eth0"], d["network"]["gateway"]')" \
    "[('10.0.2.15', '255.255.255.0', 'unknown', 17, 1500, True)] 10.0.2.2"   # this emulated card reports no link state
check "system values" "$(ask /api/status 'd["system"]["hostname"], d["system"]["kernel"].split("-")[0], d["system"]["architecture"], 10<d["system"]["processes"]<60, d["cpu"]["cores"], len(d["cpu"]["load"]), "BMIPS" in d["cpu"]["model"] or "4Kc" in d["cpu"]["model"]')" \
    "hmb2260 6.12.123 mips True 1 3 True"
check "missing sensor is null" "$(ask /api/status 'd["cpu"]["temperatureC"]')" None
check "HEAD sends no body" "$(curl -s -m 5 -I $U/api/status | tr -d '\r' | sed -n '$p')" ""
sleep 4
check "history" "$(ask /api/history 'd["intervalMs"], d["from"], d["to"]>2, len({len(d[k]) for k in ("cpuPercent","memUsedKb","rxRate","txRate")}), len(d["rxRate"])==d["to"], min(d["memUsedKb"])>1000')" "2000 0 True 1 True True"
last=$(ask /api/history 'd["to"]')
check "only new history" "$(ask "/api/history?since=$last" "d['from']==$last and len(d['cpuPercent'])==d['to']-$last<=1")" True
check "odd history numbers" "$(for q in 99999999 -1 abc ''; do ask "/api/history?since=$q" 'd["from"]'; done | tr '\n' ' ')" "0 0 0 0 "

used=$(ask /api/status 'd["filesystems"][0]["usedKb"]'); mem=$(ask /api/status 'd["memory"]["usedKb"]')
run 'dd if=/dev/zero of=/tmp/big bs=1M count=30 2>/dev/null' > /dev/null
check "a 30 MB file shows up in storage and memory" "$(ask /api/status "d['filesystems'][0]['mount'], 30000<d['filesystems'][0]['usedKb']-$used<31500, 30000<d['memory']['usedKb']-$mem<33000")" "/ True True"
run 'rm /tmp/big' > /dev/null
check "its memory comes back" "$(ask /api/status "d['memory']['usedKb']-$mem<1500 and d['filesystems'][0]['usedKb']<=$used+8")" True
key 'timeout 9 sh -c "while :; do :; done"\n'; sleep 7
check "full CPU load is measured" "$(ask /api/status '90<=d["cpu"]["usagePercent"]<=100')" True
sleep 3
head -c 40000000 /dev/zero > $T/blob
(cd $T && exec python3 -I -m http.server --bind 127.0.0.1 8097 > /dev/null 2>&1) & WEB=$!
sleep 0.5
before=$(ask /api/status 'sum(i["rxBytes"] for i in d["network"]["interfaces"])')
key 'wget -q -O /dev/null http://10.0.2.2:8097/blob\n'; sleep 9
check "a 40 MB download is counted" "$(ask /api/status "40e6<sum(i['rxBytes'] for i in d['network']['interfaces'])-$before<46e6")" True
# over the whole download the speeds must add up to the same amount
check "speeds match the amount" "$(ask /api/history '38e6<sum(d["rxRate"][-7:])*2<46e6')" True
kill $WEB

# Browsers open spare connections without asking anything
cat > $T/idle.py <<'PY'
import socket, time, urllib.request
addr = ("127.0.0.1", 8099)
idle = [socket.create_connection(addr) for _ in range(12)]
slow = socket.create_connection(addr)
slow.sendall(b"GET /api/sta")
t = time.time()
ok = all(urllib.request.urlopen("http://127.0.0.1:8099/api/status", timeout=4).status == 200 for _ in range(3))
print("PASS" if ok and time.time() - t < 1.5 else "FAIL", f": idle connections do not block others ({time.time() - t:.2f} s)")
slow.sendall(b"tus HTTP/1.1\r\n\r\n")
answer = b""
slow.settimeout(4)
while part := slow.recv(4096):
    answer += part
print("PASS" if b'"uptime"' in answer else "FAIL", ": a request in two pieces is answered")
PY
python3 -I $T/idle.py
sleep 5.5
for i in 1 2 3 4 5; do curl -s -m 5 $U/api/status > $T/s.json; sleep 1; done
echo "INFO: status $(wc -c < $T/s.json) bytes, history $(curl -s -m 5 $U/api/history | wc -c) bytes, CPU while polled: $(ask /api/status 'd["cpu"]["usagePercent"]')%"
check "web server has not crashed" "$(grep -c 'starting it again' $T/vm.log)" 1
