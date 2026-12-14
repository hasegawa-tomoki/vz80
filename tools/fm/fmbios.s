; fmbios.s - a stand-in MSX-MUSIC ROM for machines without one (vz80, MIT).
;
; vz80 can synthesise the YM2413 (ports 7Ch / 7Dh), but most programs first look for the MSX-MUSIC ROM:
; they search the slots for "OPLL" at 401Ch (the built-in ROM has "APRLOPLL" at 4018h) and only then
; write to the ports. This ROM carries that string and the entry points of the FM BIOS at their
; documented addresses, written from the published interface (MSX Datapack), not from the original ROM:
;   4110h WRTOPL  A = register, E = data: write one YM2413 register
;   4113h INIOPL  silence the chip (the work area in HL is not used)
;   4116h MSTART, 4119h MSTOP, 411Fh OPLDRV  the music driver: not here, they return at once
;   411Ch RDDATA  A = voice number, HL = 8-byte buffer: filled with zeros (the ROM voice data is not here)
;   4122h TSTBGM  A = 0 (nothing is playing)
; There is no "AB" header: the BIOS does not start this ROM and there are no CALL statements (no FM BASIC).
; Programs with their own driver (most games) work; programs that play through MSTART stay silent.
; Mount it in any free slot cell (16 KB, 4000h-7FFFh).
        .area   FMROM (ABS)
        .org    0x4018
        .ascii  "APRLOPLL"

        .org    0x4110
        jp      wrtopl
        jp      iniopl
        jp      stub            ; MSTART
        jp      stub            ; MSTOP
        jp      rddata
        jp      stub            ; OPLDRV
        jp      tstbgm

; The chip wants 12 clock cycles between the register number and the data and 84 before the next access
; (3.58 MHz clock = Z80 T-states on an MSX2; the delays below also hold at turbo speeds because vz80 paces
; the port itself when the writes go to a real chip).
wrtopl: push    af
        out     (0x7c), a
        ex      (sp), hl
        ex      (sp), hl
        ld      a, e
        out     (0x7d), a
        ex      (sp), hl
        ex      (sp), hl
        ex      (sp), hl
        ex      (sp), hl
        pop     af
stub:   ret

iniopl: push    af
        push    bc
        push    de
        ld      e, #0
        ld      a, #0x0e        ; rhythm off
        call    wrtopl
        ld      b, #9
        ld      a, #0x20        ; key off, sustain off (20h-28h)
ini1:   call    wrtopl
        inc     a
        djnz    ini1
        ld      e, #0x0f        ; volume: quietest (30h-38h)
        ld      b, #9
        ld      a, #0x30
ini2:   call    wrtopl
        inc     a
        djnz    ini2
        pop     de
        pop     bc
        pop     af
        ret

rddata: push    bc
        push    hl
        ld      b, #8
rdd1:   ld      (hl), #0
        inc     hl
        djnz    rdd1
        pop     hl
        pop     bc
        ret

tstbgm: xor     a
        ret
