#!/usr/bin/env python3
"""Build a vz80 DOS 1 disk ROM from a self-dumped MSX-DOS 1 disk ROM: the kernel stays, the floppy driver is
replaced by vz80dos1.s (assembled here with sdasz80/sdldz80 from SDCC).

  python3 mkdos1rom.py ORIGINAL.ROM OUT.ROM [--driver vz80dos1.s]

The kernel layout is checked before anything is written (jump table at 4010h, the init's three driver calls,
the OEM statement hook, GETWRK at 5FC2h, the DPB table and the boot sector template): a ROM that differs
is refused rather than patched blindly. Checked against the Sony HB-F1XDJ disk ROM (2026-11-10)."""
import sys, os, subprocess, tempfile

ORG = 0x751E                      # driver origin; everything below stays (DPB table at 74D6h, boot template at 7405h)
JPTAB = [(0x4010, ORG + 0), (0x4013, ORG + 3), (0x4016, ORG + 6), (0x4019, ORG + 9), (0x401C, ORG + 12), (0x401F, ORG + 15)]
CALLS = [(0x576F, 0xCD, ORG + 18, "INIHRD"), (0x5850, 0xCD, ORG + 21, "DRIVES"), (0x588F, 0xCD, ORG + 24, "INIENV"), (0x65AE, 0xC3, ORG + 27, "OEMSTA")]
GETWRK = (0x5FC2, bytes.fromhex("cdcd5f7e23666fe5dde1c9"))

def die(m): print("error:", m); sys.exit(1)
def main():
    a = sys.argv[1:]
    drv = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vz80dos1.s")
    if "--driver" in a: i = a.index("--driver"); drv = a[i + 1]; del a[i:i + 2]
    if len(a) != 2: die(__doc__)
    rom = bytearray(open(a[0], "rb").read())
    if len(rom) != 16384 or rom[:2] != b"AB": die("not a 16 KB disk ROM (AB header)")
    def at(x): return x - 0x4000
    def w16(x): return rom[at(x)] | rom[at(x) + 1] << 8
    for addr, _ in JPTAB:
        if rom[at(addr)] != 0xC3 or not 0x7400 <= w16(addr + 1) <= 0x7FF7: die("no driver jump at %04X" % addr)
    for addr, op, _, name in CALLS:
        if rom[at(addr)] != op or not 0x7400 <= w16(addr + 1) <= 0x7FF7: die("kernel call to %s not at %04X" % (name, addr))
    if rom[at(GETWRK[0]):at(GETWRK[0]) + len(GETWRK[1])] != GETWRK[1]: die("GETWRK not at 5FC2h")
    if rom[at(0x74E7):at(0x74E7) + 4] != bytes.fromhex("00f90002"): die("DPB table not at 74D6h")
    if rom[at(0x7405):at(0x7405) + 3] != bytes.fromhex("ebfe90"): die("boot sector template not at 7405h")
    old = {name: w16(addr + 1) for addr, _, _, name in CALLS}
    with tempfile.TemporaryDirectory() as td:
        rel = os.path.join(td, "d.rel"); ihx = os.path.join(td, "d.ihx")
        subprocess.run(["sdasz80", "-o", rel, drv], check=True)
        subprocess.run(["sdldz80", "-i", ihx, rel], check=True, capture_output=True)
        img = bytearray(); end = 0
        for l in open(ihx):
            if l[7:9] != "00": continue
            n = int(l[1:3], 16); ad = int(l[3:7], 16); d = bytes.fromhex(l[9:9 + 2 * n])
            if ad < ORG: die("driver code below %04X" % ORG)
            if ad - ORG + n > len(img): img += bytes(ad - ORG + n - len(img))
            img[ad - ORG:ad - ORG + n] = d; end = max(end, ad + n)
    if end > 0x7FF8: die("driver too large: ends at %04X" % end)
    rom[at(ORG):at(0x7FF8)] = bytes(0x7FF8 - ORG)
    rom[at(ORG):at(ORG) + len(img)] = img
    for addr, tgt in JPTAB: rom[at(addr) + 1] = tgt & 0xFF; rom[at(addr) + 2] = tgt >> 8
    for addr, _, tgt, _ in CALLS: rom[at(addr) + 1] = tgt & 0xFF; rom[at(addr) + 2] = tgt >> 8
    open(a[1], "wb").write(rom)
    print("driver %d bytes at %04X-%04X; kernel calls were %s" % (len(img), ORG, end - 1, ", ".join("%s=%04X" % kv for kv in old.items())))
main()
