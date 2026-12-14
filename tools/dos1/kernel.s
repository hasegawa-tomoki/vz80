; vz80 DOS 1 kernel (MIT, part of vz80): a clean-room MSX-DOS 1 compatible disk ROM for the vz80 virtual drives
;
; A 16 KB cartridge ROM ("AB" header) for MSX machines without a disk ROM of their own. It boots DOS-type disks
; (boot sector at C000h, called at C01Eh the way the original kernel does), offers the BDOS at F37Dh with the
; functions boot loaders and games use, the standard driver entries at 4010h-401Fh (DSKIO ...), PHYDIO through
; H_PHYD, and the MSX-DOS 1 work-area layout of a two-drive machine (DPBs at F196h/F1ABh, sector buffer at
; EF96h, FAT buffers, HIMEM = DE78h, page-0 stubs below), so programs that load at fixed addresses see the same
; memory map as on a real machine. No Disk BASIC: a disk without boot code drops into plain MSX-BASIC.
; Not supported (yet): MSXDOS.SYS, FCB writes/create/delete, a second disk interface.
;
; Disks are reached through the vz80 device-switched ports (OUT (40h),C8h; 41h-4Ch; see
; firmware/rp2350/src/vzdisk.c). Floppy units (kind 1) become drives A: and B: in order; one unit serves both.
;
; Build: python3 mkkernel.py  (sdasz80/sdldz80 from SDCC; writes VZ80DOS1.ROM)

	.area KERN (ABS)

; ---- MSX BIOS / system -------------------------------------------------------------------------
RDSLT	= 0x000c
WRSLT	= 0x0014
CALSLT	= 0x001c
ENASLT	= 0x0024
RSLREG	= 0x0138
SNSMAT	= 0x0141
CALBAS	= 0x0159
CHSNS	= 0x009c
CHGET	= 0x009f
CHPUT	= 0x00a2
BOTTOM	= 0xfc48
HIMEM	= 0xfc4a
EXPTBL	= 0xfcc1
SLTTBL	= 0xfcc5
DRVTBL	= 0xfb21
H_RUNC	= 0xfecb
H_PHYD	= 0xffa7
NIFACE	= 0xfd99	; DOS 1: disk interfaces initialised so far
READY	= 0x7d17	; MSX-BASIC: prompt / main loop (via CALBAS)

; ---- vz80 disk port --------------------------------------------------------------------------------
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

; ---- RAM map (the two-drive MSX-DOS 1 layout) -----------------------------------------------------
STUBS	= 0xdd40	; page-0 stub code, installed for a DOS boot only (below HIMEM, as the original does)
HIMEMV	= 0xde78	; HIMEM while BASIC runs
RESID	= 0xde78	; resident RAM code (HIMEM .. FAT buffer B): BDOS trampoline, SDOSON/SDOSOF/XFER, BIOS call helper
FATB	= 0xdf95	; FAT buffer drive B (3 sectors)
FATA	= 0xe596	; FAT buffer drive A
DIRBUF	= 0xed96	; directory sector buffer
SECBUF	= 0xef96	; data sector buffer
DPBA	= 0xf196	; DPB drive A (21 bytes)
DPBB	= 0xf1ab	; DPB drive B
RESSRC	= 0x7c00	; ROM copy of the resident block (mkkernel.py puts it there)
STUBSRC	= 0x7d00	; ROM copy of the stub block
; fixed work area F1C9h-F37Fh: the standard variables programs know
DISKVE	= 0xf323	; -> pointer to the disk error handler (double indirection, as in MSX-DOS 1)
BREAKV	= 0xf325	; -> pointer to the CTRL-STOP handler
BOOTDRV	= 0xf340
RAMAD0	= 0xf341
RAMAD1	= 0xf342
RAMAD2	= 0xf343
RAMAD3	= 0xf344
NDRIVE	= 0xf347
MASTER	= 0xf348
SECBUFP	= 0xf34d	; pointer to the sector buffer
DPBTBL	= 0xf355	; 8 DPB pointers
RDA8	= 0xf365	; IN A,(A8h); RET
SDOSON	= 0xf368	; JP: kernel ROM into page 1
SDOSOF	= 0xf36b	; JP: RAM into page 1
XFER	= 0xf36e	; JP: LDIR with RAM in page 1
BDOSE	= 0xf37d	; JP: the BDOS
; our own variables (inside the fixed area, below the BDOS vectors)
VARS	= 0xf2c0
curdrv	= VARS+0	; default drive
dta	= VARS+1	; 2
myslot	= VARS+3
bioslot	= VARS+4
unitmap	= VARS+5	; 2: unit of drive A / B (FFh none)
chgbits	= VARS+7	; pending media-change bits
sbdrv	= VARS+8	; sector buffer tag: drive (FFh none)
sbsec	= VARS+9	; 2
dbdrv	= VARS+11	; directory buffer tag
dbsec	= VARS+12	; 2
fatok	= VARS+14	; 2: FAT buffer valid, drive A / B
srdrv	= VARS+16	; search state: drive
srpat	= VARS+17	; 11: pattern
srsec	= VARS+28	; 2: directory sector
sridx	= VARS+30	; entry index in that sector
bdsp	= VARS+31	; 2: SP at BDOS entry (abort path)
sv_slot	= VARS+33	; trampoline: page-1 slot of the caller
sv_hl	= VARS+34	; 2
sv_de	= VARS+36	; 2
sv_bc	= VARS+38	; 2
sv_a	= VARS+40
bcall	= VARS+41	; 2: BIOS routine address for the call helper
bsave	= VARS+43	; A8h value saved by the call helper
irqa8	= VARS+44
cf_hl	= VARS+45	; 2
tmpw	= VARS+47	; 2
tmpw2	= VARS+49	; 2
tmpb	= VARS+51
recsz	= VARS+52	; 2: record size of the current FCB operation
ofs32	= VARS+54	; 4: byte offset in the file
cnt32	= VARS+58	; 4: bytes to transfer
fsize	= VARS+62	; 4
curcl	= VARS+66	; 2: current cluster
dptr	= VARS+68	; 2: DTA pointer during a transfer
recdone	= VARS+70	; 2: records done
fcbp	= VARS+72	; 2
bootsp	= VARS+74	; 2
tmpw3	= VARS+76	; 2

; DPB offsets (MSX-DOS 1)
D_DRIVE	= 0
D_MEDIA	= 1
D_SECSIZ = 2
D_DIRMSK = 4
D_DIRSHF = 5
D_CLUSMSK = 6
D_CLUSSHF = 7
D_FIRFAT = 8
D_FATCNT = 10
D_MAXENT = 11
D_FIRREC = 12
D_MAXCLUS = 14
D_FATSIZ = 16
D_FIRDIR = 17
D_FATPTR = 19
; FCB offsets
F_DRV	= 0
F_NAME	= 1
F_EX	= 12
F_RECSZ	= 14
F_SIZE	= 16
F_DATE	= 20
F_TIME	= 22
F_DEVID	= 24
F_DIRLOC = 25
F_FIRCL	= 26
F_LASTCL = 28
F_RELCL	= 30
F_CR	= 32
F_RR	= 33

; =================================================================================================
	.org 0x4000
	.ascii "AB"
	.dw init
	.dw 0
	.dw 0
	.dw 0
	.ds 6
	jp dskio	; 4010h
	jp dskchg	; 4013h
	jp getdpb	; 4016h
	jp choice	; 4019h
	jp dskfmt	; 401Ch
	ret		; 401Fh MTOFF
	nop
	nop
	jp nosys	; 4022h: the boot sector found no system file -> plain BASIC
	.ascii "vz80 DOS 1 kernel 0.1"
	.db 0

; =================================================================================================
; INIT: called by the BIOS extension ROM scan (page 0 = BIOS, page 1 = this ROM)
init:	ld hl,(BOTTOM)
	ld de,#0x8001
	rst 0x20
	ret nc		; less than 64 KB
	ld a,#6
	call SNSMAT
	rra
	ret nc		; SHIFT held: stay out of the way
	ld a,(DRVTBL)
	or a
	ret nz		; another disk interface is master already (not supported yet)
	ld hl,#0xf380-HIMEMV
	call alloc	; everything from HIMEMV up is ours now; BASIC's stack and tables move down
	; clear the fixed work area (our variables included)
	ld hl,#0xf1c9
	ld de,#0xf1ca
	ld bc,#0x380-0x1c9-1
	ld (hl),#0
	ldir
	ld hl,#0xf24f	; hook bytes (PROMPT and friends): RET
	ld b,#0x69
1$:	ld (hl),#0xc9
	inc hl
	djnz 1$
	call getslt1
	ld (myslot),a
	ld (MASTER),a
	ld (DRVTBL+1),a
	ld a,(EXPTBL)
	ld (bioslot),a
	; RAM slot of every page = the slot of page 3 (mapper machines)
	call getslt3
	ld (RAMAD0),a
	ld (RAMAD1),a
	ld (RAMAD2),a
	ld (RAMAD3),a
	ld a,#2
	ld (NDRIVE),a
	ld (DRVTBL),a
	ld hl,#SECBUF
	ld (SECBUFP),hl
	ld hl,#DPBA
	ld (DPBTBL),hl
	ld hl,#DPBB
	ld (DPBTBL+2),hl
	ld a,#0xdb	; RDA8: IN A,(A8h); RET
	ld (RDA8),a
	ld hl,#0xc9a8
	ld (RDA8+1),hl
	ld a,#0xc3
	ld (SDOSON),a
	ld (SDOSOF),a
	ld (XFER),a
	ld (BDOSE),a
	ld hl,#r_sdoson
	ld (SDOSON+1),hl
	ld hl,#r_sdosof
	ld (SDOSOF+1),hl
	ld hl,#r_xfer
	ld (XFER+1),hl
	ld hl,#r_bdos
	ld (BDOSE+1),hl
	ld hl,#deferrv
	ld (DISKVE),hl
	ld hl,#defbrkv
	ld (BREAKV),hl
	; resident RAM code
	ld hl,#RESSRC
	ld de,#RESID
	ld bc,#RESLEN
	ldir
	; DPBs: the 720 KB template until a disk is seen
	xor a
	call dpbinit
	ld a,#1
	call dpbinit
	ld a,#0xff
	ld (sbdrv),a
	ld (dbdrv),a
	ld (srdrv),a
	ld hl,#0x80
	ld (dta),hl
	call mapunits
	ld a,#0xff
	ld (chgbits),a
	call select
	jr nz,2$
	in a,(PCHG)	; forget changes from before the boot
2$:	; hooks
	ld hl,#H_PHYD
	ld de,#phydh
	call sethook
	ld hl,#H_RUNC
	ld de,#boot
	call sethook
	ld a,#1
	ld (NIFACE),a
	ret

; HL = hook, DE = routine in this ROM: RST 30h, slot, address, RET
sethook:
	ld (hl),#0xf7
	inc hl
	ld a,(myslot)
	ld (hl),a
	inc hl
	ld (hl),e
	inc hl
	ld (hl),d
	inc hl
	ld (hl),#0xc9
	ret

; Claim HL bytes at the top of RAM. The BIOS has already laid out BASIC's memory when extension ROMs are
; initialised (stack just below F380h, STKTOP/MEMSIZ/HIMEM, the file table FILTAB at HIMEM-216h), so like the
; original disk ROM we move the stack and those variables down and rebuild the two file-table entries.
MEMSIZ	= 0xf672
STKTOP	= 0xf674
SAVSTK	= 0xf6b1
FILTAB	= 0xf860
NULBUF	= 0xf862
alloc:	ld a,l
	or h
	ret z
	xor a
	sub l
	ld l,a
	ld a,#0
	sbc a,h
	ld h,a		; HL = -size
	ld c,l
	ld b,h
	add hl,sp
	ccf
	ret c
	ld de,(BOTTOM)
	sbc hl,de
	ret c
	ld a,h
	cp #2
	ret c		; keep at least 512 bytes above BOTTOM
	push bc
	ld hl,#0
	add hl,sp
	ld e,l
	ld d,h		; DE = old SP
	add hl,bc
	push hl		; new SP
	ld hl,(STKTOP)
	and a
	sbc hl,de
	ld c,l
	ld b,h
	inc bc		; bytes from SP to STKTOP inclusive
	pop hl
	ld sp,hl
	ex de,hl	; HL = old SP, DE = new SP
	ldir
	pop bc
	ld hl,(HIMEM)
	add hl,bc
	ld (HIMEM),hl
	ld de,#0x10000-0x216
	add hl,de
	ld (FILTAB),hl
	ex de,hl
	ld hl,(MEMSIZ)
	add hl,bc
	ld (MEMSIZ),hl
	ld hl,(NULBUF)
	add hl,bc
	ld (NULBUF),hl
	ld hl,(STKTOP)
	add hl,bc
	ld (STKTOP),hl
	dec hl
	dec hl
	ld (SAVSTK),hl
; (re)build BASIC's file table at FILTAB: two pointers, each entry 7 bytes + a 258-byte buffer, closed
filtab:	ld de,(FILTAB)
	ld l,e
	ld h,d
	inc hl
	inc hl
	inc hl
	inc hl
	ld a,#2
1$:	ex de,hl
	ld (hl),e
	inc hl
	ld (hl),d
	inc hl
	ex de,hl
	ld bc,#7
	ld (hl),b
	add hl,bc
	ld (hl),b
	ld bc,#0x102
	add hl,bc
	dec a
	jr nz,1$
	ret

; slot id of page 1 (this ROM) -> A
getslt1:
	xor a
	ld (tmpb),a
	call RSLREG
	rrca
	rrca
	and #3
	jr slotid
; slot id of page 3 -> A
getslt3:
	ld a,#1
	ld (tmpb),a
	call RSLREG
	rlca
	rlca
	and #3
; A = primary slot, (tmpb) = 0 for page 1 / 1 for page 3 -> A = full slot id (secondary from SLTTBL)
slotid:	ld c,a
	ld b,#0
	ld hl,#EXPTBL
	add hl,bc
	bit 7,(hl)
	ret z		; not expanded: A = primary
	ld hl,#SLTTBL
	add hl,bc
	ld b,(hl)	; secondary slot register copy: bits 1-0 page 0 .. bits 7-6 page 3
	ld a,(tmpb)
	or a
	ld a,b
	jr nz,3$
	rrca		; page 1 -> bits 1-0
	rrca
	jr 4$
3$:	rlca		; page 3 -> bits 1-0
	rlca
4$:	and #3
	rlca
	rlca
	or c
	or #0x80
	ret

; A = drive (0/1) -> DPB filled with the 720 KB template, FAT pointer set, FAT marked invalid
dpbinit:
	push af
	call dpbptr
	push ix
	pop de
	ld hl,#dpbtpl
	ld bc,#21
	ldir
	pop af
	ld (ix+D_DRIVE),a
	ld hl,#FATA
	or a
	jr z,1$
	ld hl,#FATB
1$:	ld (ix+D_FATPTR),l
	ld (ix+D_FATPTR+1),h
	ld (hl),#0xff	; FAT invalid
	ld hl,#fatok
	ld c,a
	ld b,#0
	add hl,bc
	ld (hl),#0
	ret
dpbtpl:	.db 0x00,0xf9,0x00,0x02,0x0f,0x04,0x01,0x02,0x01,0x00,0x02,0x70,0x0e,0x00,0xca,0x02,0x03,0x07,0x00,0x00,0x00

; A = drive -> IX = DPB (A, HL, DE kept)
dpbptr:	push hl
	push de
	ld hl,#DPBA
	or a
	jr z,1$
	ld hl,#DPBB
1$:	push hl
	pop ix
	pop de
	pop hl
	ret

; =================================================================================================
; BIOS access from this ROM: page 0 may be RAM (DOS environment). The helper in resident RAM maps the BIOS
; into page 0 around the call. IX = routine. Registers other than IX pass through (BC too).
bios:	ld (bcall),ix
	jp r_bcall
; page 0 -> BIOS slot
p0bios:	ld a,(bioslot)
; A = slot id -> page 0. The BIOS ENASLT cannot do this (it runs in page 0 itself); this runs from page 1 (or
; page 3) and touches no stack while page 3 is pointed at another primary slot for the secondary register.
setp0:	push bc
	push de
	ld c,a
	ld a,i
	push af		; P/V = interrupts were on
	di
	ld a,c
	and #3
	ld b,a		; primary
	bit 7,c
	jr z,2$
	ld a,c
	rrca
	rrca
	and #3
	ld e,a		; secondary for page 0
	in a,(0xa8)
	ld d,a		; A8h to restore
	and #0x3f
	ld c,a
	ld a,b
	rrca
	rrca
	or c
	out (0xa8),a	; page 3 -> that primary (no RAM there if it is not slot 3: registers only from here)
	ld a,(0xffff)
	cpl
	and #0xfc
	or e
	ld (0xffff),a
	ld e,a
	ld a,d
	out (0xa8),a	; page 3 back
	ld hl,#SLTTBL
	ld a,b
	add a,l
	ld l,a
	jr nc,1$
	inc h
1$:	ld (hl),e	; keep the BIOS copy of the secondary register right
2$:	in a,(0xa8)
	and #0xfc
	or b
	out (0xa8),a
	pop af
	jp po,3$
	ei
3$:	pop de
	pop bc
	ret

; debugging aid: HL as 4 hex digits and a space (all registers kept); not called in the release build
dbghex:	push af
	push bc
	push de
	push hl
	ld a,h
	call dbgb
	ld a,l
	call dbgb
	ld a,#0x20
	call putc
	pop hl
	pop de
	pop bc
	pop af
	ret
dbgb:	push af
	rrca
	rrca
	rrca
	rrca
	call dbgn
	pop af
dbgn:	and #0x0f
	add a,#0x30
	cp #0x3a
	jr c,1$
	add a,#7
1$:	jp putc
; print 0-terminated string at HL
puts:	ld a,(hl)
	or a
	ret z
	push hl
	call putc
	pop hl
	inc hl
	jr puts
putc:	push ix
	ld ix,#CHPUT
	call bios
	pop ix
	ret

; =================================================================================================
; Phase 2, from H_RUNC when BASIC starts: boot the disk in drive A
boot:	ld hl,#H_RUNC	; one shot
	ld b,#5
1$:	ld (hl),#0xc9
	inc hl
	djnz 1$
	ld (bootsp),sp
	ld sp,#0xc200	; BASIC's stack sits inside the sector buffer area (F08xh): use the boot area below C200h
	xor a
	ld (BOOTDRV),a
	ld de,#0
	ld hl,#SECBUF
	ld b,#1
	or a
	call dskio
	jr c,noboot
	ld a,#0xff
	ld (sbdrv),a
	ld hl,#SECBUF
	ld de,#0xc000
	ld bc,#512
	ldir
	ld a,(0xc000)
	cp #0xeb
	jr z,2$
	cp #0xe9
	jr nz,noboot
2$:	ld hl,#DISKVE	; first call, Cy = 0: a standard boot sector returns at once
	ld de,#SDOSON
	xor a
	call 0xc01e
	; DOS environment: RAM in page 0 with the BIOS entry stubs
	ld a,(RAMAD0)
	call setp0
	ld hl,#0
	ld de,#1
	ld bc,#0xff
	ld (hl),#0
	ldir
	ld hl,#STUBSRC
	ld de,#STUBS
	ld bc,#STUBLEN
	ldir
	ld hl,#p0vec
	ld b,#8
3$:	ld e,(hl)
	inc hl
	ld d,#0
	ld a,#0xc3
	ld (de),a
	inc de
	ld a,(hl)
	inc hl
	ld (de),a
	inc de
	ld a,(hl)
	inc hl
	ld (de),a
	djnz 3$
	ld hl,#DISKVE	; second call, Cy = 1: load and run the system
	ld de,#SDOSON
	xor a
	scf
	jp 0xc01e
noboot:	ld hl,#banner
	call puts
	ld sp,(bootsp)
	ret
banner:	.ascii "vz80 DOS 1 kernel 0.1\r\n"
	.db 0
p0vec:	.db 0x00
	.dw s_wboot
	.db 0x08
	.dw s_wboot
	.db 0x0c
	.dw s_rdslt
	.db 0x14
	.dw s_wrslt
	.db 0x1c
	.dw s_calslt
	.db 0x24
	.dw s_enaslt
	.db 0x30
	.dw s_callf
	.db 0x38
	.dw s_irq

; 4022h: no system file. Page 0 is RAM, page 1 this ROM. Back to the BIOS and into BASIC.
nosys:	ld sp,#0xc200	; the boot sector's stack (F51Fh) sits in BASIC's variables
	call p0bios
	call filtab	; the DOS-boot stubs lived in BASIC's file buffers: give BASIC a closed file table again
	ld hl,#banner
	call puts
	ld ix,#READY
	jp CALBAS

; =================================================================================================
; PHYDIO (BIOS 0144h) through H_PHYD: A = absolute drive, Cy = write, B = sectors, C = media, DE = sector,
; HL = address. Drives 0 and 1 are ours.
phydh:	cp #2
	jp c,dskio
	ld a,#2		; not ready
	scf
	ret

; =================================================================================================
; Driver entries (4010h ...), the same conventions as the original drivers.
select:	ld a,#VZID
	out (PDEV),a
	in a,(PDEV)
	cp #0xff-VZID
	ret
; A = drive -> A = unit (selected). Cy = 1: none
unitof:	cp #2
	jr nc,unone
	push hl
	ld hl,#unitmap
	add a,l
	ld l,a
	jr nc,1$
	inc h
1$:	ld a,(hl)
	pop hl
	cp #0xff
	jr z,unone
	out (PUNIT),a
	or a
	ret
unone:	scf
	ret
mapunits:
	ld hl,#unitmap
	ld (hl),#0xff
	inc hl
	ld (hl),#0xff
	call select
	ret nz
	in a,(PIDX)
	or a
	ret z
	ld b,a
	ld c,#0
	ld hl,#unitmap
	ld d,#0		; found
1$:	ld a,c
	out (PUNIT),a
	in a,(PKIND)
	cp #1
	jr nz,2$
	ld a,d
	cp #2
	jr nc,2$
	ld (hl),c
	inc hl
	inc d
2$:	inc c
	djnz 1$
	ld a,d
	cp #1
	ret nz
	ld a,(unitmap)
	ld (unitmap+1),a	; one unit: A and B share it
	ret
rd512:	push bc
	ld bc,#PDATA
	inir
	inir
	pop bc
	ret
wr512:	push bc
	ld bc,#PDATA
	otir
	otir
	pop bc
	ret
setsec:	ld a,e
	out (PSEC0),a
	ld a,d
	out (PSEC1),a
	ret
; NZ when the 512 bytes at HL touch page 1 (3E00h-7FFFh)
pg1:	ld a,h
	cp #0x3e
	jr c,pgno
	cp #0x80
	jr nc,pgno
	or a
	ret
pgno:	xor a
	ret

; DSKIO: Cy = write, A = drive, B = sectors, C = media, DE = sector, HL = address
; -> Cy = 1: A = 0 wp / 2 not ready / 8 record not found / 10 write fault / 12 other, B = sectors left
dskio:	push af
	push hl
	push de
	push bc
	call select
	pop bc
	pop de
	pop hl
	jp nz,ionrdy
	pop af
	push af
	call unitof
	jp c,ionrdy
	xor a
	out (PSEC2),a
	pop af
	di
	jp c,wloop
rloop:	call setsec
	xor a
	out (PCMD),a
	in a,(PCMD)
	or a
	jr nz,ioerr
	call pg1
	jr z,rdir
	push bc
	push de
	push hl
	ld hl,#SECBUF
	push hl
	call rd512
	ld a,#0xff
	ld (sbdrv),a	; the buffer no longer holds a known sector
	pop hl
	pop de
	ld bc,#512
	call XFER
	ex de,hl
	pop de
	pop bc
	jr rnext
rdir:	call rd512
rnext:	inc de
	djnz rloop
	ei
	xor a
	ret
wloop:	call setsec
	xor a
	out (PIDX),a
	call pg1
	jr z,wdir
	push bc
	push de
	push hl
	ld de,#SECBUF
	ld bc,#512
	call XFER
	ld a,#0xff
	ld (sbdrv),a
	pop hl
	push hl
	ld hl,#SECBUF
	call wr512
	pop hl
	inc h
	inc h
	pop de
	pop bc
	jr wcmd
wdir:	call wr512
wcmd:	ld a,#1
	out (PCMD),a
	in a,(PCMD)
	or a
	jr nz,ioerr
	inc de
	djnz wloop
	ei
	xor a
	ret
ioerr:	ei
	cp #1
	jr nz,ie2
	xor a
	scf
	ret
ie2:	cp #2
	jr z,iec
	cp #8
	jr z,iec
	cp #10
	jr z,iec
	ld a,#12
iec:	scf
	ret
ionrdy:	pop af
	ld a,#2
	scf
	ret

; DSKCHG: A = drive, B = 0, C = media, HL = DPB -> B = 1 unchanged / 0 unknown / -1 changed
dskchg:	push hl
	push bc
	push af
	call select
	jr nz,chnone
	pop af
	pop bc
	pop hl
	push af
	push hl
	push bc
	call unitof
	jr c,chnone
	ld d,a
	in a,(PCHG)
	ld hl,#chgbits
	or (hl)
	ld (hl),a
	ld a,d
	inc a
	ld b,a
	ld a,#0x80
chb:	rlca
	djnz chb
	ld b,a
	and (hl)
	jr z,chsame
	ld a,(hl)
	xor b
	ld (hl),a
	pop bc
	pop hl
	pop af
	push hl
	push bc
	push af
	ld de,#1
	ld hl,#SECBUF
	ld b,#1
	or a
	call dskio
	jr c,cherr3
	ld a,#0xff
	ld (sbdrv),a
	ld hl,#SECBUF
	ld b,(hl)
	pop af
	pop de
	pop hl
	ld c,e
	push bc
	call getdpb
	pop bc
	ld a,#12
	ret c
	ld a,b
	cp c
	scf
	ccf
	ld b,#0xff
	ret nz
	inc b
	ret
chsame:	pop bc
	pop hl
	pop af
	ld b,#1
	or a
	ret
cherr3:	ld d,a
	pop af
	pop bc
	pop hl
	ld a,d
	scf
	ret
chnone:	pop bc
	pop hl
	pop af
	ld a,#2
	scf
	ret

; GETDPB: A = drive, B = first FAT byte, C = media, HL = DPB -> DPB+1.. from the media byte (F8h-FBh)
getdpb:	push de
	ex de,hl
	inc de
	ld a,b
	sub #0xf8
	jr c,gdbad
	cp #4
	jr nc,gdbad
	ld l,a
	ld h,#0
	add hl,hl
	ld c,l
	ld b,h
	add hl,hl
	add hl,hl
	add hl,hl
	add hl,bc
	ld bc,#mediatbl
	add hl,bc
	ld bc,#18
	ldir
	pop de
	or a
	ret
gdbad:	pop de
	scf
	ret
; DPB+1 .. +18 for F8h (360 KB), F9h (720 KB), FAh (320 KB), FBh (640 KB)
mediatbl:
	.db 0xf8,0x00,0x02,0x0f,0x04,0x01,0x02,0x01,0x00,0x02,0x70,0x0c,0x00,0x63,0x01,0x02,0x05,0x00
	.db 0xf9,0x00,0x02,0x0f,0x04,0x01,0x02,0x01,0x00,0x02,0x70,0x0e,0x00,0xca,0x02,0x03,0x07,0x00
	.db 0xfa,0x00,0x02,0x0f,0x04,0x01,0x02,0x01,0x00,0x02,0x70,0x0a,0x00,0x3c,0x01,0x01,0x03,0x00
	.db 0xfb,0x00,0x02,0x0f,0x04,0x01,0x02,0x01,0x00,0x02,0x70,0x0a,0x00,0x7b,0x02,0x02,0x05,0x00

choice:	ld hl,#chtext
	ret
chtext:	.ascii "\r\n1 - Single sided, 9 sectors\r\n2 - Double sided, 9 sectors\r\n\r\n"
	.db 0

; DSKFMT: A = choice (1: 360 KB F8h, 2: 720 KB F9h), D = drive. Boot sector, two FATs, root directory.
dskfmt:	cp #1
	jr z,fmtok
	cp #2
	jr z,fmtok
	ld a,#12
	scf
	ret
fmtok:	ld (tmpb),a
	ld a,d
	ld (tmpw),a
	ld hl,#bootsec
	ld de,#SECBUF
	ld bc,#bootlen
	ldir
	ld hl,#SECBUF+bootlen
	ld de,#SECBUF+bootlen+1
	ld bc,#512-bootlen-1
	ld (hl),#0
	ldir
	ld a,(tmpb)
	cp #2
	jr z,fmt2
	ld hl,#SECBUF+0x13	; single sided: 720 sectors, media F8h, 2 sectors per FAT, 1 head
	ld (hl),#0xd0
	inc hl
	ld (hl),#0x02
	inc hl
	ld (hl),#0xf8
	inc hl
	ld (hl),#2
	inc hl
	inc hl
	inc hl
	inc hl
	ld (hl),#1
fmt2:	ld a,(tmpw)
	ld de,#0
	ld hl,#SECBUF
	ld b,#1
	scf
	call dskio
	ret c
	ld a,(tmpb)
	ld c,#3
	ld b,#0xf9
	cp #2
	jr z,fmt3
	ld c,#2
	ld b,#0xf8
fmt3:	ld a,c
	ld (tmpw2),a	; FATSIZ
	ld a,b
	ld (tmpw2+1),a	; media
	ld a,c
	add a,a
	add a,#7
	ld (tmpb),a	; sectors 1 .. 2 * FATSIZ + 7
	ld de,#1
fmt4:	push de
	ld hl,#SECBUF
	ld de,#SECBUF+1
	ld bc,#511
	ld (hl),#0
	ldir
	pop de
	ld a,e		; first sector of each FAT: media, FFh, FFh
	cp #1
	jr z,fmt6
	ld c,a
	ld a,(tmpw2)
	inc a
	cp c
	jr nz,fmt7
fmt6:	ld hl,#SECBUF
	ld a,(tmpw2+1)
	ld (hl),a
	inc hl
	ld (hl),#0xff
	inc hl
	ld (hl),#0xff
fmt7:	push de
	ld a,(tmpw)
	ld hl,#SECBUF
	ld b,#1
	scf
	call dskio
	pop de
	ret c
	inc de
	ld hl,#tmpb
	dec (hl)
	jr nz,fmt4
	call invall
	xor a
	ret
; boot sector: BPB of a 720 KB disk and a loader that says there is no system (the usual data disk)
bootsec:
	.db 0xeb,0xfe,0x90
	.ascii "VZ80DOS1"
	.dw 512
	.db 2
	.dw 1
	.db 2
	.dw 112
	.dw 1440
	.db 0xf9
	.dw 3
	.dw 9
	.dw 2
	.dw 0
	.db 0xd0		; C01Eh: RET NC (first call) ...
	.db 0xc3,0x22,0x40	; ... then into the kernel's "no system" entry
bootlen	= .-bootsec

; =================================================================================================
; BDOS (reached through the trampoline at F37Dh with this ROM in page 1). C = function.
bdos:	ld (bdsp),sp
	push hl		; HL is an argument of some functions (2Fh/30h, 27h): keep it across the dispatch
	ld a,c
	cp #bdfmax
	jr nc,bdnone
	ld hl,#bdtab
	add a,a
	add a,l
	ld l,a
	jr nc,1$
	inc h
1$:	ld a,(hl)
	inc hl
	ld h,(hl)
	ld l,a
	ex (sp),hl	; HL = the caller's, the routine address on the stack
	ld a,c
	ret		; into the routine
bdnone:	pop hl
	ld a,#0xff
	ret
bdtab:	.dw f_reset,f_conin,f_conout,f_none,f_none,f_none,f_dirio,f_dirin	; 00-07
	.dw f_dirin,f_puts,f_line,f_cstat,f_ver,f_dreset,f_seldsk,f_open	; 08-0F
	.dw f_close,f_sfirst,f_snext,f_err,f_sread,f_err,f_err,f_err	; 10-17
	.dw f_none,f_curdsk,f_setdta,f_alloc,f_none,f_none,f_none,f_none	; 18-1F
	.dw f_none,f_rread,f_err,f_fsize,f_setrr,f_none,f_err,f_rblock	; 20-27
	.dw f_err,f_none,f_gdate,f_none,f_gtime,f_none,f_none,f_rdabs	; 28-2F
	.dw f_wrabs							; 30
bdfmax	= (.-bdtab)/2

f_none:	xor a
	ret
f_err:	ld a,#1
	ret
f_reset:
	call p0bios
	jp 0
f_ver:	ld hl,#0x0022
	xor a
	ret
; ---- console
f_conin:
	call getch
	push af
	call putc
	pop af
	ret
f_conout:
	ld a,e
	jp putc
f_dirio:
	ld a,e
	inc a
	jr nz,f_conout
	call cstat
	ret z		; A = 0: nothing
	jp getch
f_dirin:
	jp getch
f_puts:	ex de,hl
1$:	ld a,(hl)
	cp #0x24
	ret z
	push hl
	call putc
	pop hl
	inc hl
	jr 1$
f_cstat:
	call cstat
	ret z
	ld a,#0xff
	ret
; DE -> max, count, text: a line with backspace editing, echoed
f_line:	ex de,hl
	ld b,(hl)	; max
	inc hl
	push hl		; -> count
	inc hl
	ld c,#0		; count
1$:	call getch
	cp #0x0d
	jr z,3$
	cp #8
	jr nz,2$
	ld a,c
	or a
	jr z,1$
	dec c
	dec hl
	ld a,#8
	call putc
	ld a,#0x20
	call putc
	ld a,#8
	call putc
	jr 1$
2$:	ld d,a
	ld a,c
	cp b
	jr nc,1$
	ld (hl),d
	inc hl
	inc c
	ld a,d
	call putc
	jr 1$
3$:	pop hl
	ld (hl),c
	xor a
	ret
getch:	push ix
	ld ix,#CHGET
	call bios
	pop ix
	ret
cstat:	push ix
	ld ix,#CHSNS
	call bios
	pop ix
	or a
	ret
; ---- disk, simple
f_dreset:
	xor a
	ld (curdrv),a
	ld hl,#0x80
	ld (dta),hl
	call invall
	xor a
	ret
f_seldsk:
	ld a,e
	cp #2
	jr nc,1$
	ld (curdrv),a
1$:	ld a,#2
	ret
f_curdsk:
	ld a,(curdrv)
	ret
f_setdta:
	ld (dta),de
	xor a
	ret
f_gdate:
	ld hl,#1980
	ld d,#1
	ld e,#1
	xor a
	ret
f_gtime:
	ld hl,#0
	ld d,#0
	xor a
	ret
; 1Bh: E = drive (0 default, 1 = A) -> A = sectors per cluster, BC = sector size, DE = total clusters,
; HL = free clusters, IX = DPB, IY = FAT
f_alloc:
	ld a,e
	call fcbdrv
	call ready
	call fatld
	ld bc,#0		; free
	ld hl,#2
1$:	push bc
	push hl
	call nextcl
	ld a,h
	or l
	pop hl
	pop bc
	jr nz,2$
	inc bc
2$:	inc hl
	ld de,(tmpw)	; MAXCLUS
	push hl
	or a
	sbc hl,de
	pop hl
	jr c,1$
	jr z,1$
	ld e,(ix+D_MAXCLUS)
	ld d,(ix+D_MAXCLUS+1)
	dec de
	ld h,b
	ld l,c
	ld a,(ix+D_CLUSMSK)
	inc a
	ld bc,#512
	ret

; ---- FCB common prologue: DE = FCB -> (fcbp), A = drive, IX = DPB (ready), FAT loaded
fcbpro:	ld (fcbp),de
	ld a,(de)
	call fcbdrv
	call ready
	jp fatld
; FCB drive byte (0 = default, 1 = A) -> A = drive 0/1
fcbdrv:	or a
	jr nz,1$
	ld a,(curdrv)
	ret
1$:	dec a
	ret

; 0Fh open: DE = FCB
f_open:	call fcbpro
	ld hl,(fcbp)
	inc hl
	ld de,#srpat
	ld bc,#11
	ldir
	call findfirst
	jp c,fcbfail
	; HL = directory entry
	push hl
	ld iy,(fcbp)
	ld (iy+F_RECSZ),#0x80
	ld (iy+F_RECSZ+1),#0
	ld (iy+F_EX),#0
	ld (iy+F_EX+1),#0
	ld (iy+F_CR),#0
	ld (iy+F_DEVID),#0
	ld a,(sridx)
	ld (iy+F_DIRLOC),a
	pop hl
	ld de,#22
	add hl,de	; time, date, first cluster, size
	ld e,(hl)
	inc hl
	ld d,(hl)
	inc hl
	ld (iy+F_TIME),e
	ld (iy+F_TIME+1),d
	ld e,(hl)
	inc hl
	ld d,(hl)
	inc hl
	ld (iy+F_DATE),e
	ld (iy+F_DATE+1),d
	ld e,(hl)
	inc hl
	ld d,(hl)
	inc hl
	ld (iy+F_FIRCL),e
	ld (iy+F_FIRCL+1),d
	ld (iy+F_LASTCL),e
	ld (iy+F_LASTCL+1),d
	ld (iy+F_RELCL),#0
	ld (iy+F_RELCL+1),#0
	ld a,(hl)
	ld (iy+F_SIZE),a
	inc hl
	ld a,(hl)
	ld (iy+F_SIZE+1),a
	inc hl
	ld a,(hl)
	ld (iy+F_SIZE+2),a
	inc hl
	ld a,(hl)
	ld (iy+F_SIZE+3),a
	xor a
	ret
f_close:
	xor a
	ret
fcbfail:
	ld a,#0xff
	ret

; 11h / 12h search: the entry found goes to the DTA as drive byte + 32 bytes
f_sfirst:
	call fcbpro
	ld hl,(fcbp)
	inc hl
	ld de,#srpat
	ld bc,#11
	ldir
	call findfirst
	jr srres
f_snext:
	ld a,(srdrv)
	cp #0xff
	jp z,fcbfail
	call ready
	call findnext
srres:	jp c,fcbfail
	ex de,hl
	ld hl,(dta)
	ld a,(srdrv)
	inc a
	ld (hl),a
	inc hl
	ex de,hl
	ld bc,#32
	call copyout
	xor a
	ret

; ---- directory search. Pattern in srpat (? = any). findfirst (A = drive, IX = DPB) / findnext
; -> Cy = 1 not found, else HL = entry in DIRBUF; srsec/sridx point at it.
findfirst:
	ld (srdrv),a
	ld l,(ix+D_FIRDIR)
	ld h,(ix+D_FIRDIR+1)
	ld (srsec),hl
	ld a,#0xff
	ld (sridx),a
findnext:
	ld hl,#sridx
	inc (hl)
	ld a,(hl)
	cp #16
	jr c,1$
	ld (hl),#0
	ld hl,(srsec)
	inc hl
	ld (srsec),hl
1$:	ld hl,(srsec)
	ld e,(ix+D_FIRREC)
	ld d,(ix+D_FIRREC+1)
	xor a
	sbc hl,de
	jr nc,srnone	; past the root directory
	ld a,(srdrv)
	ld de,(srsec)
	call rddir
	ld a,(sridx)
	ld l,a
	ld h,#0
	add hl,hl
	add hl,hl
	add hl,hl
	add hl,hl
	add hl,hl
	ld de,#DIRBUF
	add hl,de
	ld a,(hl)
	or a
	jr z,srnone	; end of directory
	cp #0xe5
	jr z,findnext
	push hl
	ld de,#srpat
	ld b,#11
2$:	ld a,(de)
	cp #0x3f
	jr z,3$
	cp (hl)
	jr nz,4$
3$:	inc hl
	inc de
	djnz 2$
	ld a,(hl)	; attribute: directories and volume labels are not files
	and #0x18
	pop hl
	jp nz,findnext
	or a
	ret
4$:	pop hl
	jp findnext
srnone:	ld a,#0xff
	ld (srdrv),a
	scf
	ret

; ---- reads --------------------------------------------------------------------------------------
; 14h sequential read: 128 bytes at record EX*128 + CR
f_sread:
	call fcbpro
	ld iy,(fcbp)
	ld l,(iy+F_EX)
	ld h,(iy+F_EX+1)
	ld c,(iy+F_CR)
	call ex2ofs
	ld hl,#128
	ld (recsz),hl
	ld hl,#1
	call readrecs
	ld a,l
	or a
	jr z,eofs
	ld iy,(fcbp)
	ld a,(iy+F_CR)
	inc a
	and #0x7f
	ld (iy+F_CR),a
	jr nz,1$
	inc (iy+F_EX)
	jr nz,1$
	inc (iy+F_EX+1)
1$:	xor a
	ret
eofs:	ld a,#1
	ret
; HL = EX, C = CR -> ofs32 = EX*16384 + CR*128
ex2ofs:	ld a,c
	ld e,#0
	srl a
	rr e
	ld d,a		; DE = CR*128
	ld (ofs32),de
	ld a,l
	and #3
	rrca
	rrca		; (EX & 3) << 6
	or d
	ld (ofs32+1),a
	srl h
	rr l
	srl h
	rr l		; EX >> 2
	ld (ofs32+2),hl
	ret

; 21h random read: 128 bytes at RR (3 bytes), sets EX/CR
f_rread:
	call fcbpro
	ld iy,(fcbp)
	ld l,(iy+F_RR)
	ld h,(iy+F_RR+1)
	ld a,(iy+F_RR+2)
	ld c,l
	res 7,c
	ld (iy+F_CR),c
	or a
	rl l
	rl h
	rla
	ld l,h
	ld h,a		; HL = RR >> 7
	ld (iy+F_EX),l
	ld (iy+F_EX+1),h
	call ex2ofs
	ld hl,#128
	ld (recsz),hl
	ld hl,#1
	call readrecs
	ld a,l
	or a
	jr z,eofs
	xor a
	ret

; 27h random block read: HL = records of (FCB+0Eh) bytes from RR -> HL = records read, A = 0 / 1
f_rblock:
	push hl
	call fcbpro
	ld iy,(fcbp)
	ld e,(iy+F_RECSZ)
	ld d,(iy+F_RECSZ+1)
	ld a,d
	or e
	jr nz,1$
	ld de,#128
1$:	ld (recsz),de
	call rr2ofs	; ofs32 = RR * recsz
	pop hl
	call readrecs	; HL = records
	push hl
	ld iy,(fcbp)
	ld e,(iy+F_RR)
	ld d,(iy+F_RR+1)
	add hl,de
	ld (iy+F_RR),l
	ld (iy+F_RR+1),h
	jr nc,2$
	inc (iy+F_RR+2)
	jr nz,2$
	ld a,(recsz+1)
	or a
	jr nz,2$
	ld a,(recsz)
	cp #64
	jr nc,2$
	inc (iy+F_RR+3)
2$:	pop hl
	ld a,h
	or l
	jp z,eofs
	xor a
	ret
; ofs32 = RR (3 or 4 bytes) * recsz
rr2ofs:	ld iy,(fcbp)
	ld l,(iy+F_RR)
	ld h,(iy+F_RR+1)
	ld e,(iy+F_RR+2)
	ld d,(iy+F_RR+3)
	ld a,(recsz+1)
	or a
	jr nz,1$
	ld a,(recsz)
	cp #64
	jr c,1$
	ld d,#0		; 3-byte record number
1$:	ld (tmpw),hl
	ld (tmpw2),de
	ld hl,#0
	ld (ofs32),hl
	ld (ofs32+2),hl
	ld bc,(recsz)
	ld a,#16
2$:	srl b
	rr c
	jr nc,3$
	push af
	push bc
	ld hl,(ofs32)
	ld de,(tmpw)
	add hl,de
	ld (ofs32),hl
	ld hl,(ofs32+2)
	ld de,(tmpw2)
	adc hl,de
	ld (ofs32+2),hl
	pop bc
	pop af
3$:	push af
	ld hl,(tmpw)
	add hl,hl
	ld (tmpw),hl
	ld hl,(tmpw2)
	adc hl,hl
	ld (tmpw2),hl
	pop af
	dec a
	jr nz,2$
	ret

; 23h file size -> RR = ceil(size / recsz)
f_fsize:
	call fcbpro
	ld iy,(fcbp)
	ld e,(iy+F_RECSZ)
	ld d,(iy+F_RECSZ+1)
	ld a,d
	or e
	jr nz,1$
	ld de,#128
1$:	ld (recsz),de
	ld l,(iy+F_SIZE)
	ld h,(iy+F_SIZE+1)
	ld e,(iy+F_SIZE+2)
	ld d,(iy+F_SIZE+3)
	ld bc,(recsz)
	dec bc
	add hl,bc
	jr nc,2$
	inc de
2$:	inc bc
	call div32
	ld (iy+F_RR),l
	ld (iy+F_RR+1),h
	ld (iy+F_RR+2),e
	ld a,(recsz+1)
	or a
	jr nz,3$
	ld a,(recsz)
	cp #64
	jr nc,3$
	ld (iy+F_RR+3),d
3$:	xor a
	ret
; DE:HL / BC -> DE:HL (quotient); 16-bit remainder, enough for record sizes up to 32 KB
div32:	ld (tmpw),bc
	ld bc,#0
	ld (tmpw2),bc
	ld a,#32
1$:	add hl,hl
	rl e
	rl d
	push hl
	ld hl,(tmpw2)
	adc hl,hl
	ld (tmpw2),hl
	ld bc,(tmpw)
	or a
	sbc hl,bc
	jr c,2$
	ld (tmpw2),hl
	pop hl
	inc l
	jr 3$
2$:	pop hl
3$:	dec a
	jr nz,1$
	ret

; 24h set random record: RR = EX*128 + CR
f_setrr:
	call fcbpro
	ld iy,(fcbp)
	ld l,(iy+F_EX)
	ld h,(iy+F_EX+1)
	ld e,(iy+F_CR)
	ld d,#0
	ld c,#0
	ld a,#7
1$:	add hl,hl
	rl c
	dec a
	jr nz,1$
	add hl,de
	jr nc,2$
	inc c
2$:	ld (iy+F_RR),l
	ld (iy+F_RR+1),h
	ld (iy+F_RR+2),c
	ld (iy+F_RR+3),#0
	xor a
	ret

; readrecs: HL = records wanted, ofs32 = start, recsz; (fcbp), IX = DPB. Copies to the DTA.
; -> HL = records actually read (a record counts when at least one byte of it exists).
readrecs:
	ld (recdone),hl
	ld hl,(fcbp)
	ld bc,#F_SIZE
	add hl,bc
	ld e,(hl)
	inc hl
	ld d,(hl)
	inc hl
	ld (fsize),de
	ld e,(hl)
	inc hl
	ld d,(hl)
	ld (fsize+2),de
	; cnt32 = records * recsz
	ld de,(recsz)
	ld (tmpw),de
	ld de,#0
	ld (tmpw2),de
	ld bc,(recdone)
	ld hl,#0
	ld (cnt32),hl
	ld (cnt32+2),hl
	ld a,#16
1$:	srl b
	rr c
	jr nc,2$
	push af
	push bc
	ld hl,(cnt32)
	ld de,(tmpw)
	add hl,de
	ld (cnt32),hl
	ld hl,(cnt32+2)
	ld de,(tmpw2)
	adc hl,de
	ld (cnt32+2),hl
	pop bc
	pop af
2$:	push af
	ld hl,(tmpw)
	add hl,hl
	ld (tmpw),hl
	ld hl,(tmpw2)
	adc hl,hl
	ld (tmpw2),hl
	pop af
	dec a
	jr nz,1$
	; available = size - ofs (none if ofs >= size); cnt = min(cnt, available)
	ld hl,(fsize)
	ld de,(ofs32)
	or a
	sbc hl,de
	ld (tmpw),hl
	ld hl,(fsize+2)
	ld de,(ofs32+2)
	sbc hl,de
	ld (tmpw2),hl
	jp c,rrnone
	ld hl,(cnt32+2)
	ld de,(tmpw2)
	or a
	sbc hl,de
	jr c,3$		; cnt < avail
	jr nz,4$
	ld hl,(cnt32)
	ld de,(tmpw)
	or a
	sbc hl,de
	jr c,3$
4$:	ld hl,(tmpw)	; cnt = avail
	ld (cnt32),hl
	ld hl,(tmpw2)
	ld (cnt32+2),hl
3$:	ld hl,(cnt32)
	ld de,(cnt32+2)
	ld a,h
	or l
	or d
	or e
	jp z,rrnone
	; records read = ceil(cnt / recsz)
	ld hl,(cnt32)
	ld de,(cnt32+2)
	ld bc,(recsz)
	dec bc
	add hl,bc
	jr nc,5$
	inc de
5$:	inc bc
	call div32
	ld (recdone),hl
	; transfer loop
	ld hl,(dta)
	ld (dptr),hl
	call seekcl	; (curcl) = cluster holding ofs32, Cy = chain ended
	jp c,rrdone
xloop:	ld hl,(ofs32)
	ld a,h
	and #1
	ld h,a		; HL = offset inside the sector
	ld (tmpw),hl
	ld a,(ofs32+1)
	rra
	and (ix+D_CLUSMSK)	; sector index inside the cluster
	ld c,a
	ld b,#0
	ld hl,(curcl)
	call cl2sec	; DE = first sector of the cluster
	ex de,hl
	add hl,bc
	ex de,hl	; DE = sector
	ld a,(ix+D_DRIVE)
	call rdsec
	; chunk = min(512 - offset, cnt)
	ld hl,#512
	ld de,(tmpw)
	or a
	sbc hl,de
	ld (tmpw2),hl
	ld hl,(cnt32+2)
	ld a,h
	or l
	jr nz,6$
	ld hl,(cnt32)
	ld de,(tmpw2)
	or a
	sbc hl,de
	jr nc,6$
	ld hl,(cnt32)
	ld (tmpw2),hl
6$:	ld hl,#SECBUF
	ld de,(tmpw)
	add hl,de
	ld de,(dptr)
	ld bc,(tmpw2)
	call copyout
	ld (dptr),de
	ld hl,(ofs32)
	ld de,(tmpw2)
	add hl,de
	ld (ofs32),hl
	jr nc,7$
	ld hl,(ofs32+2)
	inc hl
	ld (ofs32+2),hl
7$:	ld hl,(cnt32)
	ld de,(tmpw2)
	or a
	sbc hl,de
	ld (cnt32),hl
	jr nc,8$
	ld hl,(cnt32+2)
	dec hl
	ld (cnt32+2),hl
8$:	ld hl,(cnt32)
	ld de,(cnt32+2)
	ld a,h
	or l
	or d
	or e
	jr z,rrdone
	; next cluster when the offset left this one (sector aligned and sector index 0)
	ld hl,(ofs32)
	ld a,h
	and #1
	or l
	jp nz,xloop	; inside a sector
	ld a,(ofs32+1)
	rra
	and (ix+D_CLUSMSK)
	jp nz,xloop	; another sector of the same cluster
	ld hl,(curcl)
	call nextcl
	ld (curcl),hl
	call clend
	jp nc,xloop
rrdone:	ld hl,(recdone)
	ret
rrnone:	ld hl,#0
	ret

; seekcl: (curcl) = cluster of ofs32 in the file (fcbp), using the FCB's last-cluster cache. Cy = past the end.
seekcl:	ld iy,(fcbp)
	ld hl,(ofs32)
	ld de,(ofs32+2)
	ld a,(ix+D_CLUSSHF)
	add a,#8		; bytes per cluster = 2 ^ (CLUSSHF + 8)
	ld b,a
1$:	srl d
	rr e
	rr h
	rr l
	djnz 1$
	ld e,(iy+F_RELCL)	; HL = wanted relative cluster
	ld d,(iy+F_RELCL+1)
	or a
	sbc hl,de
	jr c,2$		; before the cached one: start from the first cluster
	ld c,(iy+F_LASTCL)
	ld b,(iy+F_LASTCL+1)
	jr 3$
2$:	add hl,de
	ld de,#0
	ld c,(iy+F_FIRCL)
	ld b,(iy+F_FIRCL+1)
3$:	ld (curcl),bc	; walk HL clusters from BC, DE = relative number of BC
4$:	ld a,h
	or l
	jr z,5$
	push hl
	push de
	ld hl,(curcl)
	call nextcl
	ld (curcl),hl
	call clend
	pop de
	pop hl
	ret c
	inc de
	dec hl
	jr 4$
5$:	ld (iy+F_RELCL),e
	ld (iy+F_RELCL+1),d
	ld hl,(curcl)
	ld (iy+F_LASTCL),l
	ld (iy+F_LASTCL+1),h
	or a
	ret

; ---- 2Fh / 30h absolute sectors: L = drive, H = count, DE = sector, DTA -> A = 0 / DSKIO error code
f_rdabs:
	or a
	jr abs1
f_wrabs:
	scf
abs1:	push af
	push hl
	push de
	call c,invall	; writes: forget the buffers
	pop de
	pop hl
	pop af
	ld b,h
	ld c,l
	ld hl,(dta)
	ld a,c
	ld c,#0xf9
	call dskio
	ret c
	xor a
	ret

; =================================================================================================
; Disk layer
; A = drive: media change check; rebuild the DPB from the boot sector when needed. IX = DPB, (tmpw) = MAXCLUS.
ready:	push af
	call dpbptr
	pop af
	push af
	push ix
	pop hl
	ld b,#0
	ld c,(ix+D_MEDIA)
	call dskchg
	jr c,rderr
	ld a,b
	cp #1
	jr z,1$
	pop af
	push af
	call rebuild
	jr c,rderr
1$:	pop af
	ld l,(ix+D_MAXCLUS)
	ld h,(ix+D_MAXCLUS+1)
	ld (tmpw),hl
	ret
rderr:	pop hl
	jp diskerr
; A = drive: DPB from the BPB in sector 0 (falls back to the media byte table), buffers invalidated
rebuild:
	push af
	call invdrv
	pop af
	push af
	ld de,#0
	ld hl,#SECBUF
	ld b,#1
	or a
	call dskio
	jp c,rberr
	ld a,#0xff
	ld (sbdrv),a
	pop af
	call dpbptr
	ld hl,(SECBUF+0x0b)
	ld de,#512
	or a
	sbc hl,de
	jp nz,rbmedia
	ld a,(SECBUF+0x0d)	; sectors per cluster
	or a
	jp z,rbmedia
	ld (ix+D_SECSIZ),#0
	ld (ix+D_SECSIZ+1),#2
	ld (ix+D_DIRMSK),#0x0f
	ld (ix+D_DIRSHF),#4
	ld b,a
	dec a
	ld (ix+D_CLUSMSK),a
	ld c,#1
	ld a,b
1$:	rra
	jr c,2$
	inc c
	jr 1$
2$:	ld (ix+D_CLUSSHF),c	; log2(spc) + 1
	ld hl,(SECBUF+0x0e)	; reserved sectors
	ld (ix+D_FIRFAT),l
	ld (ix+D_FIRFAT+1),h
	ld a,(SECBUF+0x10)
	ld (ix+D_FATCNT),a
	ld a,(SECBUF+0x11)
	ld (ix+D_MAXENT),a
	ld a,(SECBUF+0x15)
	ld (ix+D_MEDIA),a
	ld a,(SECBUF+0x16)
	ld (ix+D_FATSIZ),a
	cp #4
	jr nc,rbmedia	; FAT bigger than the buffer
	ld hl,(SECBUF+0x0e)	; FIRDIR = reserved + fats * fatsiz
	ld a,(SECBUF+0x10)
	ld b,a
	ld e,(ix+D_FATSIZ)
	ld d,#0
3$:	add hl,de
	djnz 3$
	ld (ix+D_FIRDIR),l
	ld (ix+D_FIRDIR+1),h
	ld de,(SECBUF+0x11)	; FIRREC = FIRDIR + root entries / 16
	srl d
	rr e
	srl d
	rr e
	srl d
	rr e
	srl d
	rr e
	add hl,de
	ld (ix+D_FIRREC),l
	ld (ix+D_FIRREC+1),h
	ex de,hl		; MAXCLUS = (total - FIRREC) / spc + 1
	ld hl,(SECBUF+0x13)
	or a
	sbc hl,de
	ld a,(ix+D_CLUSSHF)
	dec a
	jr z,5$
	ld b,a
4$:	srl h
	rr l
	djnz 4$
5$:	inc hl
	ld (ix+D_MAXCLUS),l
	ld (ix+D_MAXCLUS+1),h
	or a
	ret
rbmedia:
	ld b,(ix+D_MEDIA)	; no usable BPB: the boot sector's media byte if plausible, else the old one
	ld a,(SECBUF+0x15)
	cp #0xf8
	jr c,6$
	ld b,a
6$:	push ix
	pop hl
	ld a,(ix+D_DRIVE)
	ld c,(ix+D_MEDIA)
	call getdpb
	ret
rberr:	pop hl
	scf
	ret
; A = drive: forget the buffers and the FAT of that drive (A kept)
invdrv:	push af
	ld hl,#fatok
	ld c,a
	ld b,#0
	add hl,bc
	ld (hl),#0
	ld a,#0xff
	ld (sbdrv),a
	ld (dbdrv),a
	ld (srdrv),a
	pop af
	ret
invall:	push af
	xor a
	call invdrv
	ld a,#1
	call invdrv
	pop af
	ret

; A = drive, DE = sector -> SECBUF (cached)
rdsec:	ld hl,#sbdrv
	cp (hl)
	jr nz,1$
	ld hl,(sbsec)
	or a
	sbc hl,de
	ret z
1$:	push af
	push de		; DSKIO advances DE: keep the sector number for the tag
	ld hl,#SECBUF
	ld b,#1
	or a
	call dskio
	pop de
	jr c,2$
	pop af
	ld (sbdrv),a
	ld (sbsec),de
	or a
	ret
2$:	pop hl
	jp diskerr
; A = drive, DE = sector -> DIRBUF (cached)
rddir:	ld hl,#dbdrv
	cp (hl)
	jr nz,1$
	ld hl,(dbsec)
	or a
	sbc hl,de
	ret z
1$:	push af
	push de
	ld hl,#DIRBUF
	ld b,#1
	or a
	call dskio
	pop de
	jr c,2$
	pop af
	ld (dbdrv),a
	ld (dbsec),de
	or a
	ret
2$:	pop hl
	jp diskerr

; A = drive, IX = DPB: load the FAT if needed -> IY = FAT buffer (A kept)
fatld:	push af
	ld l,(ix+D_FATPTR)
	ld h,(ix+D_FATPTR+1)
	push hl
	pop iy
	ld hl,#fatok
	ld c,a
	ld b,#0
	add hl,bc
	ld a,(hl)
	or a
	jr nz,1$
	push hl
	ld e,(ix+D_FIRFAT)
	ld d,(ix+D_FIRFAT+1)
	ld b,(ix+D_FATSIZ)
	push iy
	pop hl
	ld a,(ix+D_DRIVE)
	or a
	call dskio
	pop hl
	jr c,2$
	ld (hl),#1
1$:	pop af
	ret
2$:	pop hl
	jp diskerr

; HL = cluster, IX = DPB -> HL = next cluster (FAT12)
nextcl:	push de
	push bc
	ld e,l
	ld d,h
	srl h
	rr l		; HL = cl/2
	add hl,de	; HL = cl*3/2
	ld c,(ix+D_FATPTR)
	ld b,(ix+D_FATPTR+1)
	add hl,bc
	ld a,(hl)
	inc hl
	ld h,(hl)
	ld l,a
	bit 0,e
	jr z,1$
	srl h
	rr l
	srl h
	rr l
	srl h
	rr l
	srl h
	rr l
	jr 2$
1$:	ld a,h
	and #0x0f
	ld h,a
2$:	pop bc
	pop de
	ret
; HL = cluster -> Cy when it is an end mark or invalid (< 2, >= FF8h)
clend:	ld a,h
	and #0x0f
	cp #0x0f
	jr nz,1$
	ld a,l
	cp #0xf8
	ccf
	ret c
	scf
	ret
1$:	ld a,h
	or a
	jr nz,2$
	ld a,l
	cp #2
	ret c
2$:	or a
	ret
; HL = cluster -> DE = first sector = (cl - 2) * spc + FIRREC (HL kept)
cl2sec:	push hl
	dec hl
	dec hl
	ld a,(ix+D_CLUSSHF)
	dec a
	jr z,2$
	ld b,a
1$:	add hl,hl
	djnz 1$
2$:	ld e,(ix+D_FIRREC)
	ld d,(ix+D_FIRREC+1)
	add hl,de
	ex de,hl
	pop hl
	ret

; copy BC bytes from HL (a buffer in page 3) to DE (anywhere; page 1 holds RAM during the copy)
copyout:
	ld a,b
	or c
	ret z
	jp XFER

; disk error inside the BDOS: A = DSKIO code -> (DISKVE) -> handler, entered with RAM in page 1,
; C = code, A = drive. A handler is not expected to return; the default one aborts the BDOS call.
diskerr:
	ld c,a
	ld a,(curdrv)
	ld hl,(DISKVE)
	ld e,(hl)
	inc hl
	ld d,(hl)
	ex de,hl
	jp r_errjmp
deferrv:			; pointer -> handler (double indirection)
	.dw r_deferr
defbrkv:
	.dw r_defbrk

; =================================================================================================
; Resident RAM code (RESID), assembled at its run address; mkkernel.py stores the bytes at RESSRC.
	.org RESID
r_sdoson:			; kernel ROM into page 1, every register and the interrupt state kept
	push af
	push bc
	push de
	push hl
	push ix
	ld a,(MASTER)
	jr r_ena1
r_sdosof:			; RAM into page 1
	push af
	push bc
	push de
	push hl
	push ix
	ld a,(RAMAD1)
r_ena1:	ld c,a
	ld a,i
	ld a,c
	ld h,#0x40
	ld ix,#ENASLT
	jp po,1$
	call r_bcallx
	ei
	jr 2$
1$:	call r_bcallx
2$:	pop ix
	pop hl
	pop de
	pop bc
	pop af
	ret
r_xfer:				; LDIR HL -> DE, BC bytes, with RAM in page 1
	call r_sdosof
	ldir
	jp r_sdoson
; BIOS call with page 0 forced to the BIOS slot for the call. IX = routine (r_bcallx) or (bcall) (r_bcall).
r_bcallx:
	ld (bcall),ix
r_bcall:
	push bc
	push af
	in a,(0xa8)
	ld (bsave),a
	and #0xfc
	ld c,a
	ld a,(bioslot)
	and #3
	or c
	out (0xa8),a
	pop af
	pop bc
	call r_bgo
	push af		; put page 0 back as it was; the other pages stay as the routine left them (ENASLT!)
	push bc
	in a,(0xa8)
	and #0xfc
	ld c,a
	ld a,(bsave)
	and #3
	or c
	out (0xa8),a
	pop bc
	pop af
	ret
r_bgo:	push hl
	ld hl,(bcall)
	ex (sp),hl
	ret		; into the routine, with the stack as before
; BDOS trampoline at F37Dh: remember the caller's page-1 slot, map the kernel, call, map that slot back
r_bdos:	ld (sv_hl),hl
	ld (sv_de),de
	ld (sv_bc),bc
	ld (sv_a),a
	in a,(0xa8)
	rrca
	rrca
	and #3
	ld c,a
	ld b,#0
	ld hl,#EXPTBL
	add hl,bc
	bit 7,(hl)
	jr z,1$
	ld hl,#SLTTBL
	add hl,bc
	ld a,(hl)
	rrca
	rrca
	and #3
	rlca
	rlca
	or c
	or #0x80
	ld c,a
1$:	ld a,c
	ld (sv_slot),a
	call r_sdoson
	ld hl,(sv_hl)
	ld de,(sv_de)
	ld bc,(sv_bc)
	ld a,(sv_a)
	call bdos
	ld (sv_hl),hl
	ld (sv_bc),bc
	ld (sv_de),de
	ld (sv_a),a
	ld a,(sv_slot)
	ld h,#0x40
	ld ix,#ENASLT
	call r_bcallx
	ld hl,(sv_hl)
	ld bc,(sv_bc)
	ld de,(sv_de)
	ld a,(sv_a)
	ei
	ret
; jump to a disk error handler (HL) with RAM in page 1
r_errjmp:
	push hl
	call r_sdosof
	pop hl
	jp (hl)
; default disk error handler: back into the kernel, unwind to the BDOS caller with A = FFh
r_deferr:
	call r_sdoson
	ld sp,(bdsp)
	ld a,#0xff
	ret
r_defbrk:
	ret
RESLEN	= .-RESID

; =================================================================================================
; Page-0 stubs for the DOS environment (RAM in page 0), copied to STUBS at boot. They flip page 0 to the BIOS
; around the BIOS routine with the primary slot register only (the secondary slot of page 0 stays as the
; BIOS left it). Assembled at the run address; mkkernel.py stores the bytes at STUBSRC.
	.org STUBS
s_p0bios:			; page 0 -> BIOS; keeps AF
	push af
	push bc
	in a,(0xa8)
	and #0xfc
	ld c,a
	ld a,(bioslot)
	and #3
	or c
	out (0xa8),a
	pop bc
	pop af
	ret
s_p0ram:			; page 0 -> RAM; keeps AF
	push af
	push bc
	in a,(0xa8)
	and #0xfc
	ld c,a
	ld a,(RAMAD0)
	and #3
	or c
	out (0xa8),a
	pop bc
	pop af
	ret
s_rdslt:
	call s_p0bios
	call RDSLT
	jp s_p0ram
s_wrslt:
	call s_p0bios
	call WRSLT
	jp s_p0ram
s_calslt:
	call s_p0bios
	call CALSLT
	jp s_p0ram
s_enaslt:
	bit 7,h
	jr nz,1$
	bit 6,h
	jr nz,1$
	jr s_ena0
1$:	call s_p0bios
	call ENASLT
	jp s_p0ram
; ENASLT for page 0 (the BIOS one cannot: it runs in page 0). A = slot. The secondary slot register of a
; primary slot other than page 3's is reached with page 3 pointed at it for a moment; the code doing that
; runs from page 0 RAM (helper copied to 0040h), as the original kernel does.
s_ena0:	push bc
	push de
	push hl
	ld c,a
	ld a,i
	push af
	di
	ld a,c
	and #3
	ld b,a		; primary
	bit 7,c
	jr z,4$
	ld a,c
	rrca
	rrca
	and #3
	ld e,a		; secondary bits for page 0
	in a,(0xa8)
	ld d,a
	rlca
	rlca
	and #3
	cp b
	jr z,2$		; page 3 is in that primary already: FFFFh is right here
	ld hl,#s_help
	push de
	ld de,#0x40
	ld bc,#s_helplen
	ldir
	pop de
	ld a,d
	and #0x3f
	ld c,a
	ld a,b
	rrca
	rrca
	or c		; page 3 -> target primary
	call 0x40	; helper: E = new register value afterwards
	jr 3$
2$:	ld a,(0xffff)
	cpl
	and #0xfc
	or e
	ld (0xffff),a
	ld e,a
3$:	ld hl,#SLTTBL
	ld a,b
	add a,l
	ld l,a
	jr nc,6$
	inc h
6$:	ld (hl),e
4$:	in a,(0xa8)
	and #0xfc
	or b
	out (0xa8),a
	pop af
	jp po,5$
	ei
5$:	pop hl
	pop de
	pop bc
	ret
s_help:	out (0xa8),a	; A = page 3 -> target primary; D = value to restore; E = secondary bits
	ld a,(0xffff)
	cpl
	and #0xfc
	or e
	ld (0xffff),a
	ld e,a
	ld a,d
	out (0xa8),a
	ret
s_helplen = .-s_help
s_callf:			; RST 30h from RAM: slot and address follow the call
	ld (cf_hl),hl
	pop hl
	push af
	push de
	ld a,(hl)
	inc hl
	ld (tmpw3+1),a	; slot -> IYH
	xor a
	ld (tmpw3),a
	ld e,(hl)
	inc hl
	ld d,(hl)
	inc hl
	ld (tmpw),de	; address -> IX
	ld (tmpw2),hl	; return address past the inline bytes
	pop de
	pop af
	ld hl,(tmpw2)
	push hl
	ld ix,(tmpw)
	ld iy,(tmpw3)
	ld hl,(cf_hl)
	jp s_calslt
s_irq:				; 0038h with RAM in page 0: run the BIOS KEYINT with the BIOS in page 0
	push af
	in a,(0xa8)
	ld (irqa8),a
	and #0xfc
	push bc
	ld c,a
	ld a,(bioslot)
	and #3
	or c
	out (0xa8),a
	pop bc
	call 0x0038
	di
	ld a,(irqa8)
	out (0xa8),a
	pop af
	ei
	ret
s_wboot:			; 0000h / 0008h from RAM: BIOS back into page 0 and restart
	call s_p0bios
	jp 0
STUBLEN	= .-STUBS
