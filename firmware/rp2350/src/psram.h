#pragma once
#include <stdbool.h>
#include <stdint.h>
#define PSRAM_BASE   0x11000000u
#define PSRAM_SIZE   (8u * 1024 * 1024)
// Layout: 0-960 KB mapper RAM expansion (segments 4..63), 960 KB-1 MB work area (below), 1-6.25 MB
// virtual cartridges (5.25 MB: the turboR firmware 2 MB plus a 1 MB ROM with its SRAM and more), 6.25-7.75 MB
// two floppy image units (768 KB each, shared by the internal disk ROM's virtual drives and the Nextor FDD
// rows; four until 2026-11-12), top 256 KB: the VRAM shadow (128 KB), then the shadows of the machine's kanji driver and
// FM-BASIC ROMs (48 KB, PSRAM_ROMS), 80 KB free.
// Work area (64 KB): +0 hard disk write-back blocks (16 KB), +0x4000 hard disk dirty maps (4 KB),
// +0x5000 FDC format track buffer (8 KB), +0x7000 Z80 PC/SP trace rings (8 KB), +0x9000 hard disk line cache table (21 KB), +0xE400 its 4 KB granule buffer.
#define PSRAM_WORK     (PSRAM_BASE + 0xF0000u)
#define PSRAM_WORK_HDD (PSRAM_WORK)
#define PSRAM_WORK_TRK (PSRAM_WORK + 0x5000u)
#define PSRAM_WORK_TRC (PSRAM_WORK + 0x7000u)
#define PSRAM_WORK_HDC (PSRAM_WORK + 0x9000u)
#define PSRAM_WORK_HDC_BUF (PSRAM_WORK + 0xE400u)   // 4 KiB granule staging for hdcache.c
#define PSRAM_WORK_PCM (PSRAM_WORK + 0xF400u)       // 2 KiB turboR PCM sample queue (audio.c)
#define PSRAM_CART_LO  (PSRAM_BASE + 0x100000u)
#define PSRAM_CART_HI  (PSRAM_BASE + 0x640000u)
#define PSRAM_FDD_MAX  0xC0000u
_Static_assert(0x640000u + 2u * 0xC0000u <= PSRAM_SIZE - 0x40000u, "two floppy units fit below the VRAM shadow");   // FDD_POOL in fdc.h
#define PSRAM_FDD(d)   (PSRAM_BASE + 0x640000u + (uint32_t)(d) * PSRAM_FDD_MAX)
#define PSRAM_VRAM     (PSRAM_BASE + PSRAM_SIZE - 0x40000u)
#define PSRAM_ROMS     (PSRAM_BASE + PSRAM_SIZE - 0x20000u)   // msx.c: rom_kanji 32 KB, rom_fm 16 KB
#define PSRAM_NOCACHE_BASE 0x15000000u   // same window, cache bypassed
typedef struct { uint8_t mfid, kgd, eid[6]; bool ok; uint32_t sck_hz; } psram_info_t;
// Bring the APS6404L on XIP CS1 up in QPI mode. clkdiv = QMI clock divider (>=2).
psram_info_t psram_init(unsigned clkdiv);
psram_info_t psram_info(void);
