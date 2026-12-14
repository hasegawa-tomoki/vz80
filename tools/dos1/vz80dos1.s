; vz80 driver for an MSX-DOS 1 disk ROM (MIT, part of vz80)
;
; Replaces the floppy controller driver of a self-dumped MSX-DOS 1 disk ROM (16 KB, "AB" at 4000h) so that
; the kernel talks to the vz80 virtual drives through the device-switched I/O ports (OUT (40h) selects the
; "vz80 disk" device, ports 41h-4Ch carry the sector protocol; see firmware/rp2350/src/vzdisk.c and
; tools/nextor/vz80drv.mac). The kernel keeps its RAM-resident part in F1C9h-F37Fh as the original does,
; which is what boot-sector games that load at fixed addresses (E000h...) need.
;
; Driver calling conventions as the kernel uses them (checked against the Sony HB-F1XDJ driver):
;   DSKIO  Cy = write, A = drive (0/1, relative), B = sectors, C = media, DE = logical sector, HL = address
;          -> Cy = 1: A = 0 wp / 2 not ready / 8 record not found / 10 write fault / 12 other, B = sectors left
;   DSKCHG A = drive, B = 0, C = media, HL = DPB -> B = 1 unchanged / 0 unknown / -1 changed (Cy = error, A)
;   GETDPB A = drive, B = first FAT byte, C = media, HL = DPB -> DPB+1.. filled, Cy = 1 unknown media
;   CHOICE -> HL = choice text   DSKFMT A = choice, D = drive   MTOFF, INIHRD, OEMSTA: nothing to do
;   DRIVES F: Z = one drive asked (CTRL at boot) -> L = drives; C must survive   INIENV: work area init
; The kernel passes its 9-byte work area through GETWRK (5FC2h, IX = HL = work area):
;   +0/+1 unit of drive 0/1 (FFh none), +2 pending media-change bits (bit n = unit n), +3 floppy units found
;
; Assemble: sdasz80 -o vz80dos1.rel vz80dos1.s ; sdldz80 -i vz80dos1.ihx vz80dos1.rel   (mkdos1rom.py does it)

	.area DRV (ABS)
	.org 0x751e

VZID	= 0xc8
PDEV	= 0x40
PCMD	= 0x41
PSEC0	= 0x42
PSEC1	= 0x43
PSEC2	= 0x44
PUNIT	= 0x45
PDATA	= 0x46
PIDX	= 0x47
PCHG	= 0x48
PKIND	= 0x4c

GETWRK	= 0x5fc2	; kernel: IX = HL = this interface's work area
SECBUF	= 0xf34d	; kernel: pointer to the 512-byte sector buffer
XFER	= 0xf36e	; kernel (RAM): LDIR HL -> DE, BC bytes, with RAM in page 1 (the ROM is away meanwhile)
BOOTTPL	= 0x7405	; boot sector template of the original ROM (BPB + loader), 0D1h bytes, kept as is
DPBTBL	= 0x74d6	; DPB table of the original ROM: 18 bytes per media byte F8h..FBh, kept as is

; ---- entry table: mkdos1rom.py points the kernel's jump table and its three init calls here ----
	jp	dskio		; 751Eh
	jp	dskchg		; 7521h
	jp	getdpb		; 7524h
	jp	choice		; 7527h
	jp	dskfmt		; 752Ah
	ret			; 752Dh MTOFF
	nop
	nop
	jp	inihrd		; 7530h
	jp	drives		; 7533h
	jp	inienv		; 7536h
	scf			; 7539h OEMSTA: no CALL statements of our own
	ret

; ---- helpers -----------------------------------------------------------------------------------
; Select the device. Z = it answered (IN 40h = ~ID). Corrupts A.
select:	ld	a,#VZID
	out	(PDEV),a
	in	a,(PDEV)
	cp	#0xff-VZID
	ret

; A = drive -> A = unit, selected on the device. Cy = 1 when the drive has no unit. IX = work area.
unitof:	cp	#2
	jr	nc,unone
	push	hl
	push	de
	ld	e,a
	ld	d,#0
	push	ix
	pop	hl
	add	hl,de
	ld	a,(hl)
	pop	de
	pop	hl
	cp	#0xff
	jr	z,unone
	out	(PUNIT),a
	or	a
	ret
unone:	scf
	ret

; Map the floppy units of the board (kind 1) to drives 0 and 1. IX = work area.
mapunits:
	ld	(ix+0),#0xff
	ld	(ix+1),#0xff
	ld	(ix+3),#0
	call	select
	ret	nz
	in	a,(PIDX)	; unit count
	or	a
	ret	z
	ld	b,a
	ld	c,#0		; unit
	push	ix
	pop	hl		; HL -> next map entry
mu1:	ld	a,c
	out	(PUNIT),a
	in	a,(PKIND)
	cp	#1
	jr	nz,mu2
	ld	a,(ix+3)
	cp	#2
	jr	nc,mu2
	ld	(hl),c
	inc	hl
	inc	(ix+3)
mu2:	inc	c
	djnz	mu1
	ld	a,(ix+3)
	cp	#1
	ret	nz
	ld	a,(ix+0)
	ld	(ix+1),a	; one unit: drives A and B share it, like a one-drive machine
	ret

; 512 bytes board -> (HL), HL += 512
rd512:	push	bc
	ld	bc,#PDATA	; B = 0: 256 per INIR
	inir
	inir
	pop	bc
	ret
; 512 bytes (HL) -> board, HL += 512
wr512:	push	bc
	ld	bc,#PDATA
	otir
	otir
	pop	bc
	ret
setsec:	ld	a,e
	out	(PSEC0),a
	ld	a,d
	out	(PSEC1),a
	ret
; NZ when a 512-byte block at HL touches page 1 (3E00h-7FFFh): the ROM would be in the way, go via SECBUF
pg1:	ld	a,h
	cp	#0x3e
	jr	c,pgno
	cp	#0x80
	jr	nc,pgno
	or	a
	ret
pgno:	xor	a
	ret

; ---- INIHRD / DRIVES / INIENV -------------------------------------------------------------------
inihrd:	ret

; Always two drives (one with CTRL held), whatever the board has, exactly like the original driver: the
; kernel sizes its RAM-resident part (DPBs, FAT buffers, the page-0 stubs for a DOS boot) from this count,
; and boot-sector games that load at fixed addresses were made for the two-drive layout (Fray loads
; E000h-E5BBh, which lands on the stubs when only one drive is declared; 2026-11-10).
drives:	push	bc
	push	af
	call	GETWRK
	call	mapunits
	pop	af
	ld	l,#2
	jr	nz,drv1
	ld	l,#1		; one drive asked
drv1:	pop	bc
	ret

inienv:	call	GETWRK
	call	mapunits
	ld	(ix+2),#0xff	; every unit counts as changed at its first access
	call	select
	ret	nz
	in	a,(PCHG)	; forget changes from before the boot
	ret

; ---- DSKIO -------------------------------------------------------------------------------------
dskio:	push	af
	push	hl
	push	de
	push	bc
	call	GETWRK
	call	select
	pop	bc
	pop	de
	pop	hl
	jp	nz,ionrdy
	pop	af
	push	af		; A = drive again (select left its answer in A), Cy stays on the stack
	call	unitof
	jp	c,ionrdy
	xor	a
	out	(PSEC2),a
	pop	af		; Cy = write
	di
	jr	c,wloop
rloop:	call	setsec
	xor	a
	out	(PCMD),a	; read the sector into the board buffer
	in	a,(PCMD)
	or	a
	jr	nz,ioerr
	call	pg1
	jr	z,rdir
	push	bc
	push	de
	push	hl
	ld	hl,(SECBUF)
	push	hl
	call	rd512
	pop	hl		; HL = SECBUF
	pop	de		; DE = destination
	ld	bc,#512
	call	XFER		; SECBUF -> destination, DE advances
	ex	de,hl
	pop	de
	pop	bc
	jr	rnext
rdir:	call	rd512
rnext:	inc	de
	djnz	rloop
	ei
	xor	a
	ret
wloop:	call	setsec
	xor	a
	out	(PIDX),a	; buffer index 0
	call	pg1
	jr	z,wdir
	push	bc
	push	de
	push	hl
	ld	de,(SECBUF)
	ld	bc,#512
	call	XFER		; source -> SECBUF
	pop	hl
	push	hl
	ld	hl,(SECBUF)
	call	wr512
	pop	hl
	inc	h
	inc	h		; HL += 512
	pop	de
	pop	bc
	jr	wcmd
wdir:	call	wr512
wcmd:	ld	a,#1
	out	(PCMD),a	; write the board buffer to the sector
	in	a,(PCMD)
	or	a
	jr	nz,ioerr
	inc	de
	djnz	wloop
	ei
	xor	a
	ret
; A = board status -> DOS 1 error code, B = sectors left (the failed one included)
ioerr:	ei
	cp	#1
	jr	nz,ie2
	xor	a		; write protected
	scf
	ret
ie2:	cp	#2
	jr	z,iec		; not ready
	cp	#8
	jr	z,iec		; record not found
	cp	#10
	jr	z,iec		; write fault
	ld	a,#12
iec:	scf
	ret
ionrdy:	pop	af
	ld	a,#2
	scf
	ret

; ---- DSKCHG ------------------------------------------------------------------------------------
dskchg:	push	hl
	push	bc
	push	af
	call	GETWRK
	call	select
	jr	nz,chnone	; (test before the POP AF below restores the caller's flags)
	pop	af
	pop	bc
	pop	hl
	push	af
	push	hl
	push	bc
	call	unitof
	jr	c,chnone
	ld	d,a
	in	a,(PCHG)
	or	(ix+2)
	ld	(ix+2),a	; pending change bits of every unit
	ld	a,d
	inc	a
	ld	b,a
	ld	a,#0x80
chb:	rlca
	djnz	chb		; A = 1 << unit
	ld	b,a
	and	(ix+2)
	jr	z,chsame
	ld	a,(ix+2)
	xor	b
	ld	(ix+2),a	; this unit's bit is consumed
	pop	bc
	pop	hl
	pop	af		; A = drive
	push	hl
	push	bc
	push	af
	ld	de,#1		; first FAT sector -> SECBUF, its first byte names the media
	ld	hl,(SECBUF)
	ld	b,#1
	or	a		; read
	call	dskio
	jr	c,cherr3
	ld	hl,(SECBUF)
	ld	b,(hl)
	pop	af
	pop	de		; E = media the kernel knows
	pop	hl		; HL = DPB
	ld	c,e
	push	bc
	call	getdpb
	pop	bc
	ld	a,#12
	ret	c
	ld	a,b
	cp	c
	scf
	ccf
	ld	b,#0xff		; changed
	ret	nz
	inc	b		; same media byte: unknown, the kernel looks again
	ret
chsame:	pop	bc
	pop	hl
	pop	af
	ld	b,#1		; unchanged
	or	a
	ret
cherr3:	ld	d,a
	pop	af
	pop	bc
	pop	hl
	ld	a,d
	scf
	ret
chnone:	pop	bc
	pop	hl
	pop	af
chnrdy:	ld	a,#2
	scf
	ret

; ---- GETDPB: 18 bytes from the original ROM's table, media F8h..FBh --------------------------------
getdpb:	push	de
	ex	de,hl
	inc	de		; DPB+1 = MEDIA
	ld	a,b
	sub	#0xf8
	jr	c,gdbad
	cp	#4
	jr	nc,gdbad
	ld	l,a
	ld	h,#0
	add	hl,hl
	ld	c,l
	ld	b,h
	add	hl,hl
	add	hl,hl
	add	hl,hl
	add	hl,bc		; * 18
	ld	bc,#DPBTBL
	add	hl,bc
	ld	bc,#18
	ldir
	pop	de
	or	a
	ret
gdbad:	pop	de
	scf
	ret

; ---- CHOICE / DSKFMT -----------------------------------------------------------------------------
choice:	ld	hl,#chtext
	ret
chtext:	.ascii	"\r\n1 - Single sided, 9 sectors\r\n2 - Double sided, 9 sectors\r\n\r\n"
	.db	0

; A = choice (1: 360 KB F8h, 2: 720 KB F9h), D = drive. Writes the boot sector (the original ROM's template),
; both FATs and the root directory; the data area is left alone. Scratch: work area +4 media, +5 FATSIZ,
; +6 drive, +7 sectors left.
dskfmt:	cp	#1
	jr	z,fmtok
	cp	#2
	jr	z,fmtok
	ld	a,#12		; bad parameter
	scf
	ret
fmtok:	ld	e,a
	push	de
	call	GETWRK
	pop	de
	ld	(ix+6),d
	ld	(ix+4),#0xf9
	ld	(ix+5),#3
	ld	a,e
	cp	#2
	jr	z,fmt1
	ld	(ix+4),#0xf8
	ld	(ix+5),#2
fmt1:	ld	hl,#BOOTTPL
	ld	de,(SECBUF)
	ld	bc,#0xd1
	ldir
	ex	de,hl
	ld	b,#512-0xd1
fz1:	ld	(hl),#0
	inc	hl
	djnz	fz1
	ld	a,(ix+4)
	cp	#0xf8
	jr	nz,fmt2
	ld	hl,(SECBUF)	; single sided: 720 sectors, media F8h, 2 sectors per FAT, 1 head
	ld	bc,#0x13
	add	hl,bc
	ld	(hl),#0xd0
	inc	hl
	ld	(hl),#0x02
	inc	hl
	ld	(hl),#0xf8
	inc	hl
	ld	(hl),#2
	inc	hl
	inc	hl
	inc	hl
	inc	hl
	ld	(hl),#1
fmt2:	ld	a,(ix+6)
	ld	de,#0
	ld	hl,(SECBUF)
	ld	b,#1
	scf
	call	dskio		; boot sector
	ret	c
	ld	a,(ix+5)
	add	a,a
	add	a,#7
	ld	(ix+7),a	; sectors 1 .. 2 * FATSIZ + 7: FATs and the root directory
	ld	de,#1
fmt4:	push	de
	ld	hl,(SECBUF)
	ld	b,#0
fz2:	ld	(hl),#0
	inc	hl
	ld	(hl),#0
	inc	hl
	djnz	fz2
	pop	de
	ld	a,e		; the first sector of each FAT: media, FFh, FFh
	cp	#1
	jr	z,fmt6
	ld	c,a
	ld	a,(ix+5)
	inc	a
	cp	c
	jr	nz,fmt7
fmt6:	ld	hl,(SECBUF)
	ld	a,(ix+4)
	ld	(hl),a
	inc	hl
	ld	(hl),#0xff
	inc	hl
	ld	(hl),#0xff
fmt7:	push	de
	ld	a,(ix+6)
	ld	hl,(SECBUF)
	ld	b,#1
	scf
	call	dskio
	pop	de
	ret	c
	inc	de
	dec	(ix+7)
	jr	nz,fmt4
	xor	a
	ret
