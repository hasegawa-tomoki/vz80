	.area BT (ABS)
	.org 0xc01e
BDOS	= 0xf37d
	ret nc
	ld sp,#0xc800
	ld de,#m_boot
	call puts
	; RDABS sector 0 -> C900h
	ld de,#0xc900
	ld c,#0x1a
	call BDOS
	ld hl,#0x0100
	ld de,#0
	ld c,#0x2f
	call BDOS
	call phex
	ld hl,#0xc900
	call pmem
	; open HELLO.TXT
	ld de,#fcb
	ld c,#0x0f
	call BDOS
	call phex
	ld a,(fcb+0x10)
	call phex
	ld a,(fcb+0x11)
	call phex
	ld a,(fcb+0x1a)
	call phex
	; random block read 20 bytes of size 1
	ld hl,#1
	ld (fcb+0x0e),hl
	ld hl,#0
	ld (fcb+0x21),hl
	ld (fcb+0x23),hl
	ld de,#0xc900
	ld c,#0x1a
	call BDOS
	ld hl,#20
	ld de,#fcb
	ld c,#0x27
	call BDOS
	call phex
	ld a,l
	call phex
	ld hl,#0xc900
	ld b,#20
1$:	ld e,(hl)
	inc hl
	push hl
	push bc
	ld c,#2
	call BDOS
	pop bc
	pop hl
	djnz 1$
	ld de,#m_done
	call puts
2$:	jr 2$
puts:	ld c,#9
	jp BDOS
phex:	push af
	rrca
	rrca
	rrca
	rrca
	call pnib
	pop af
	call pnib
	ld e,#0x20
	ld c,#2
	jp BDOS
pnib:	and #0x0f
	add a,#0x30
	cp #0x3a
	jr c,3$
	add a,#7
3$:	ld e,a
	ld c,#2
	jp BDOS
pmem:	ld b,#8
4$:	ld a,(hl)
	inc hl
	push hl
	push bc
	call phex
	pop bc
	pop hl
	djnz 4$
	ret
m_boot:	.ascii "BDOS TEST\r\n$"
m_done:	.ascii "\r\nDONE$"
fcb:	.db 0
	.ascii "HELLO   TXT"
	.ds 24
