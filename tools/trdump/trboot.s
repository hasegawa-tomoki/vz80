; trboot.s - boot sector of trdump.dsk: starts TRDUMP.COM straight from the disk ROM, no MSXDOS.SYS needed.
; MIT, part of vz80. Assembled by mkdisk.py (sdasz80) into offset 1Eh of sector 0.
;
; The disk ROM (MSX-DOS 1 kernel, the MSX-DOS 2 kernel of the turboR, Nextor) calls C01Eh twice: with Cy
; reset from BASIC (nothing to do) and with Cy set from the DOS environment, HL -> where to store the disk
; error handler, DE = the routine that puts the kernel back into page 1 (SDOSON). At that point page 0 is
; RAM with the BIOS entry stubs and page 1 is still the kernel ROM. TRDUMP's 16 KB buffer reaches into
; page 1, so this loader does what MSXDOS.SYS does: page 1 becomes RAM (SDOSOF) and every BDOS call goes
; through 0005h, where the hook below switches the kernel in for the call and out again. BDOS function 0
; (program end) comes back to the menu. TRDUMP writes its files to the current drive, i.e. this disk.
; Everything must stay inside the first 256 bytes of the sector (C01Eh-C0FFh); the FCB may run past it
; because only the fields written here matter to OPEN and RDBLK.

BDOS	= 0xf37d	; kernel BDOS entry (FCB calls)
SDOSOF	= 0xf36b	; RAM into page 1
_DIRIN	= 0x07
_STROUT	= 0x09
_OPEN	= 0x0f
_SETDTA	= 0x1a
_RDBLK	= 0x27

	.area BT (ABS)
	.org 0xc01e
	ret nc			; BASIC environment: nothing to start here
	ld (kon+1),de
	ld de,#errvec
	ld (hl),e
	inc hl
	ld (hl),d		; disk errors come to "err" below
	ld a,#0xc3
	ld (5),a
	ld hl,#hook
	ld (6),hl		; 0005h: BDOS entry for TRDUMP (and for this loader)
menu:	ld sp,#0xf51f
	call SDOSOF		; page 1 = RAM (the hook switches the kernel in per call)
	ld de,#m_menu
	call strout
key:	ld c,#_DIRIN
	call 5
	ld hl,#0x80
	ld (hl),#0		; command tail: empty = MAIN/SUB/KANJI/TITLE
	cp #'1'
	jr z,run
	cp #'2'
	jr nz,key
	ld (hl),#1
	inc hl
	ld (hl),#'A'		; command tail "A" = ALL
run:	ld de,#fcb
	ld c,#_OPEN
	call 5
	inc a
	jr z,nofile
	ld de,#0x100
	ld c,#_SETDTA
	call 5
	ld hl,#1
	ld (fcb+14),hl		; record size 1
	ld hl,#0
	ld (fcb+33),hl
	ld (fcb+35),hl		; random record 0 (the FCB is reused on the next run)
	ld hl,#0x3f00		; read up to 3F00h bytes to 0100h
	ld de,#fcb
	ld c,#_RDBLK
	call 5
	jp 0x100		; TRDUMP ends with BDOS 0 -> hook -> menu
nofile:	ld de,#m_nofile
err1:	call strout
	jp menu
strout:	ld c,#_STROUT
	jp 5

errvec:	.dw err
err:	ld de,#m_err		; disk error (write protected?): back to the menu
	jr err1

kon:	jp 0			; SDOSON (address patched above)
hook:	ld a,c
	or a
	jp z,menu		; BDOS 0: program end
	call kon		; SDOSON / SDOSOF keep every register (checked in the HB-F1XDJ disk ROM)
	call BDOS
	jp SDOSOF		; its RET returns to the caller

m_menu:	.ascii "\r\n1:MAIN/SUB/KANJI/TITLE\r\n2:ALL\r\n$"
m_nofile: .ascii "no TRDUMP.COM$"
m_err:	.ascii "\r\ndisk error$"
fcb:	.db 0
	.ascii "TRDUMP  COM"
	.ds 25			; the rest of the FCB (zeros)
