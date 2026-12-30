#!/usr/bin/env python3
"""Copy the box's flash over the network, reading everything twice.

Usage: backup-flash.py <http://address> <token> <output directory> [pages]

Writes nand.bin (data), oob.bin (spare areas), report.txt and SHA256SUMS.
A page whose two readings differ is read again; it must match a previous reading.
"""
import hashlib
import os
import sys
import time
import urllib.request
from collections import Counter

PAGE, OOB, REC = 2048, 64, 2048 + 64 + 4
STEP = 4096         # pages per request (8 MB of flash)

base, token, out = sys.argv[1:4]
pages = int(sys.argv[4]) if len(sys.argv) > 4 else 0x20000000 // PAGE
os.makedirs(out, exist_ok=True)


def fetch(start, count):
    for attempt in range(5):
        try:
            with urllib.request.urlopen(f"{base}/flash/{token}/{start}/{count}", timeout=30) as r:
                data = r.read()
            if len(data) == count * REC:
                return data
            print(f"  short answer at page {start}: {len(data)} bytes, retrying", flush=True)
        except OSError as e:
            print(f"  page {start}: {e}, retrying", flush=True)
        time.sleep(1 + attempt)
    sys.exit(f"FAILED at page {start}; backup is incomplete")


unstable, unreadable, corrected, blank_noise, unresolved = [], [], 0, 0, []
t0 = time.time()
with open(f"{out}/nand.bin.part", "wb") as nand, open(f"{out}/oob.bin.part", "wb") as oob:
    for start in range(0, pages, STEP):
        n = min(STEP, pages - start)
        a, b = bytearray(fetch(start, n)), fetch(start, n)
        if a != b:
            for i in range(n):
                s = slice(i * REC, (i + 1) * REC - 4)       # status may differ, contents may not
                if a[s] != b[s]:
                    unstable.append(start + i)
                    votes = Counter([bytes(a[s]), b[s]] + [fetch(start + i, 1)[:-4] for _ in range(5)])
                    best, count = votes.most_common(1)[0]
                    a[s] = best
                    if count < 4:
                        unresolved.append(start + i)
        for i in range(n):
            r = i * REC
            status = int.from_bytes(a[r + REC - 4:r + REC], "little")
            corrected += bin(status >> 8 & 15).count("1")
            for s in range(4):
                if status >> s & 1:
                    sector = a[r + s * 512:r + s * 512 + 512]
                    if sum(8 - bin(x).count("1") for x in sector if x != 255) <= 16:
                        blank_noise += 1            # an erased sector with a few flipped bits
                    else:
                        unreadable.append((start + i, s))
            nand.write(a[r:r + PAGE])
            oob.write(a[r + PAGE:r + PAGE + OOB])
        done = start + n
        if done == pages or (start // STEP) % 8 == 7:
            t = time.time() - t0
            print(f"{done * PAGE >> 20} of {pages * PAGE >> 20} MB, {t:.0f} s", flush=True)

sums = []
for name in ("nand.bin", "oob.bin"):
    os.replace(f"{out}/{name}.part", f"{out}/{name}")
    h = hashlib.sha256()
    with open(f"{out}/{name}", "rb") as f:
        while chunk := f.read(1 << 22):
            h.update(chunk)
    sums.append(f"{h.hexdigest()}  {name}")
open(f"{out}/SHA256SUMS", "w", newline="\n").write("\n".join(sums) + "\n")

bad_blocks = sorted({p // 64 for p, _ in unreadable})
report = [
    f"pages read twice: {pages}",
    f"pages that differed between readings: {len(unstable)}, still uncertain: {len(unresolved)} {unresolved[:20]}",
    f"sectors with errors corrected by the controller: {corrected}",
    f"erased sectors with a few flipped bits (harmless): {blank_noise}",
    f"unreadable sectors: {len(unreadable)} in {len(bad_blocks)} blocks: {bad_blocks[:60]}",
    *sums,
]
open(f"{out}/report.txt", "w", newline="\n").write("\n".join(report) + "\n")
open(f"{out}/unreadable.txt", "w", newline="\n").writelines(f"page {p} sector {s}\n" for p, s in unreadable)
print("\n".join(report))
