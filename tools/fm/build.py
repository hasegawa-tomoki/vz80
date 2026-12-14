#!/usr/bin/env python3
"""Assemble fmbios.s (sdasz80 / sdldz80 from SDCC) into fmbios.rom: 16 KB, 4000h-7FFFh, FFh-filled."""
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
with tempfile.TemporaryDirectory() as td:
    rel = os.path.join(td, "f.rel"); ihx = os.path.join(td, "f.ihx")
    subprocess.run(["sdasz80", "-o", rel, os.path.join(here, "fmbios.s")], check=True)
    subprocess.run(["sdldz80", "-i", ihx, rel], check=True, capture_output=True)
    rom = bytearray(b"\xff" * 0x4000)
    for l in open(ihx):
        if l[7:9] != "00": continue
        n = int(l[1:3], 16); a = int(l[3:7], 16)
        if a < 0x4000 or a + n > 0x8000: sys.exit("code outside 4000-7FFF: %04X" % a)
        rom[a - 0x4000:a - 0x4000 + n] = bytes.fromhex(l[9:9 + 2 * n])
assert rom[0x18:0x20] == b"APRLOPLL" and rom[0:2] != b"AB"
open(os.path.join(here, "fmbios.rom"), "wb").write(rom)
print("fmbios.rom: 16384 bytes")
