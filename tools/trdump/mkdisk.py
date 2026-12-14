#!/usr/bin/env python3
"""Make trdump.dsk: a 720 KB MSX 2DD image (FAT12, like the Web UI's "イメージ作成") whose boot sector (trboot.s,
assembled here with sdasz80/sdldz80 from SDCC) runs TRDUMP.COM from the disk ROM without any DOS system file.
    python3 tools/trdump/mkdisk.py [out.dsk] [extra files...]       (default: tools/trdump/trdump.dsk + trdump.com)"""
import os, subprocess, sys, tempfile, time
here = os.path.dirname(os.path.abspath(__file__))
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "trdump.dsk")
files = [("TRDUMP  COM", os.path.join(here, "trdump.com"))]
for p in sys.argv[2:]:
    n, _, e = os.path.basename(p).upper().partition(".")
    files.append(("%-8s%-3s" % (n[:8], e[:3]), p))

# boot code
with tempfile.TemporaryDirectory() as td:
    rel = os.path.join(td, "b.rel"); ihx = os.path.join(td, "b.ihx")
    subprocess.run(["sdasz80", "-o", rel, os.path.join(here, "trboot.s")], check=True)
    subprocess.run(["sdldz80", "-i", ihx, rel], check=True, capture_output=True)
    code = {}
    for l in open(ihx):
        if l[7:9] != "00": continue
        n = int(l[1:3], 16); a = int(l[3:7], 16)
        for i, b in enumerate(bytes.fromhex(l[9:9 + 2 * n])): code[a + i] = b
    lo, hi = min(code), max(code) + 1
    if lo != 0xC01E or hi - 25 > 0xC100: sys.exit("boot code must sit in C01E-C0FF (got %04X-%04X)" % (lo, hi - 1))
    boot = bytes(code.get(a, 0) for a in range(lo, hi))

# layout: 1440 sectors of 512 bytes, 1 reserved, 2 FATs x 3 sectors, 112 root entries (7 sectors), 2 sectors per cluster
SEC, SPC, FATS, SPF, ROOT, TOTAL, MEDIA = 512, 2, 2, 3, 112, 1440, 0xF9
DATA0 = 1 + FATS * SPF + ROOT * 32 // SEC          # 14
img = bytearray(TOTAL * SEC)
s0 = img[0:SEC]
s0[0:11] = b"\xEB\xFE\x90VZ80    "
s0[11:28] = bytes([0, 2, SPC, 1, 0, FATS, ROOT, 0, TOTAL & 255, TOTAL >> 8, MEDIA, SPF, 0, 9, 0, 2, 0])
s0[0x1E:0x1E + len(boot)] = boot
s0[510] = 0x55; s0[511] = 0xAA
img[0:SEC] = s0
for s in range(DATA0, TOTAL): img[s * SEC:(s + 1) * SEC] = b"\xE5" * SEC    # data area like a freshly formatted disk

fat = [0] * ((TOTAL - DATA0) // SPC + 2); fat[0] = 0xF00 | MEDIA; fat[1] = 0xFFF
root = bytearray(); nxt = 2
for name, path in files:
    data = open(path, "rb").read(); n = (len(data) + SPC * SEC - 1) // (SPC * SEC)
    first = nxt
    for i in range(n):
        fat[nxt] = 0xFFF if i == n - 1 else nxt + 1
        off = (DATA0 + (nxt - 2) * SPC) * SEC; chunk = data[i * SPC * SEC:(i + 1) * SPC * SEC]
        img[off:off + len(chunk)] = chunk; nxt += 1
    t = time.localtime(os.path.getmtime(path))
    dt = ((t.tm_year - 1980) << 9) | (t.tm_mon << 5) | t.tm_mday; tm = (t.tm_hour << 11) | (t.tm_min << 5) | (t.tm_sec // 2)
    e = bytearray(32); e[0:11] = name.encode(); e[11] = 0x20
    e[22:24] = tm.to_bytes(2, "little"); e[24:26] = dt.to_bytes(2, "little")
    e[26:28] = first.to_bytes(2, "little"); e[28:32] = len(data).to_bytes(4, "little"); root += e
    print("%s %6d bytes, cluster %d-%d" % (name, len(data), first, nxt - 1))
fb = bytearray(SPF * SEC)
for i in range(0, len(fat) - 1, 2):
    a, b = fat[i], fat[i + 1] if i + 1 < len(fat) else 0
    fb[i // 2 * 3:i // 2 * 3 + 3] = bytes([a & 255, (a >> 8) | ((b & 15) << 4), b >> 4])
for f in range(FATS): img[(1 + f * SPF) * SEC:(1 + (f + 1) * SPF) * SEC] = fb
img[(1 + FATS * SPF) * SEC:(1 + FATS * SPF) * SEC + len(root)] = root
open(out, "wb").write(img)
print("boot code %d bytes (C01E-%04X), %s %d bytes" % (len(boot), lo + len(boot) - 1, out, len(img)))
