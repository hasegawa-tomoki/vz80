#!/usr/bin/env python3
"""Assemble kernel.s (sdasz80/sdldz80) into VZ80DOS1.ROM, a 16 KB cartridge ROM.
The two RAM-resident blocks are assembled at their run addresses (RESID DF00h, STUBS DDEDh) and stored in the
ROM at RESSRC (7C00h) and STUBSRC (7D00h), where the kernel copies them from."""
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
src = os.path.join(here, "kernel.s"); out = os.path.join(here, "VZ80DOS1.ROM")   # the name the Web UI looks for in /vz80 (disk system: DOS 1)
RESID, RESSRC, STUBS, STUBSRC = 0xDE78, 0x7C00, 0xDD40, 0x7D00
with tempfile.TemporaryDirectory() as td:
    rel = os.path.join(td, "k.rel"); ihx = os.path.join(td, "k.ihx")
    subprocess.run(["sdasz80", "-o", rel, src], check=True)
    subprocess.run(["sdldz80", "-i", ihx, rel], check=True, capture_output=True)
    rom = bytearray(b"\xff" * 16384); used = bytearray(16384); hi = 0; reslen = stublen = 0
    for l in open(ihx):
        if l[7:9] != "00": continue
        n = int(l[1:3], 16); a = int(l[3:7], 16); d = bytes.fromhex(l[9:9 + 2 * n])
        for i, b in enumerate(d):
            ad = a + i
            if RESID <= ad < RESID + 0x100: ra = RESSRC + ad - RESID; reslen = max(reslen, ad - RESID + 1)
            elif STUBS <= ad < RESID: ra = STUBSRC + ad - STUBS; stublen = max(stublen, ad - STUBS + 1)
            elif 0x4000 <= ad < 0x8000: ra = ad; hi = max(hi, ad + 1)
            else: sys.exit("byte outside the ROM and the RAM blocks: %04X" % ad)
            o = ra - 0x4000
            if used[o]: sys.exit("overlap at ROM %04X" % ra)
            used[o] = 1; rom[o] = b
    if hi > RESSRC: sys.exit("kernel code runs into the RAM block copies (ends at %04X)" % hi)
    open(out, "wb").write(rom)
    print("kernel code 4000-%04X (%d bytes), resident %d bytes, stubs %d bytes -> %s" % (hi - 1, hi - 0x4000, reslen, stublen, os.path.basename(out)))
