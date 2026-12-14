#pragma once
#include <stdint.h>
#include <stdbool.h>
// Persistent settings in the last 4 KiB sector of the 16 MiB XIP window.
// Default levels of the synthesized SCC and FM and of the turboR PCM (percent), used while the stored value is 0
// (350 since 2026-12-15; only board 2.0 has the audio output).
#define SCC_VOL_DEFAULT 350u
#define FM_VOL_DEFAULT 350u
#define PCM_VOL_DEFAULT 350u
typedef struct {
    uint32_t magic, version, size;   // size = sizeof(settings_t) when written: fields are append-only, newer
                                     // firmware keeps everything an older one stored (crc sits right before size bytes end)
    uint8_t autostart;          // run automatically when an MSX clock is present at boot
    uint8_t speed;              // 0 = MSX2 (paced to 3.58 MHz), 1 = max (unthrottled), 2 = turboR-like (5x)
    uint8_t reserved[2];
    uint32_t vdp_gap_us;
    uint32_t refresh_us;
    uint32_t try_b;             // boot the slot B image once on the next boot (see slot.h)
    uint32_t b_len;             // bytes of the image in slot B
    uint32_t sys_mhz;           // RP2350 system clock (150 default; 200 / 250 overclock), applied at boot
    uint32_t clk_pending;       // set while booting with a non-default clock; still set at the next boot = it failed -> back to 150
    uint32_t launch_log;        // debug trace of the last trial launch (bit0 A jumped, bit1 B started, bit2 B not plausible, bit3 A fell back)
    uint32_t unused_gap_text_us, unused_gap_blank_us;   // former per-mode VDP gaps (kept for the layout; ignored since 0.3.19)
    uint32_t ram_kb;            // mapper RAM size: 64 (as the machine) / 256 / 512 / 1024; segments beyond 64 KiB live in PSRAM
    uint32_t cart_sel[2];       // virtual cartridge in slot 1 / 2: (shelf index + 1) | mapper type << 8; 0 = none
    uint32_t fd_cfg[2];         // drive A / B: mode (0 physical, 1 virtual, 2 none) | (shelf index + 1) << 8 | write-protect << 24
    uint32_t cart_cell[4];      // virtual cartridges (0.4.1): (shelf index + 1) | type << 8 | primary slot << 16 | secondary << 20; 0 = none
    uint32_t fd_port[2];        // vz80 disk port units 1 / 2 (Nextor, 0.4.1): (shelf index + 1) | write-protect << 24; 0 = none
    uint32_t vd[6];             // Nextor rows V1..V6 in order (0.4.2): kind (1 FDD, 2 HDD) << 28 | (shelf index + 1) | write-protect << 24; 0 = no row
    uint32_t board;             // 0 auto-detect, 1 = board 1.0 (UART link, LED on GPIO45), 2 = board 2.0 (SPI link, LED via ESP32, audio on GPIO45)
    uint32_t board_seen;        // last auto-detected board (1 / 2, 0 unknown): decides the GPIO45 role at boot before the ESP32 is up
    uint32_t machine;           // 0 = the machine as it is (MSX2, HB-F1XDJ), 1 = MSX turboR (S1990 / timer / PCM ports emulated, MSX-JE hidden; needs the ROM overrides)
    uint32_t rom_ovr[4];        // built-in ROM overrides (shelf index + 1, 0 = none): [0] MAIN ROM 32 KB, [1] SUB ROM 16 KB, [2] Kanji driver/BASIC 32 KB, [3] spare
    uint32_t tone_hz;           // 2.0: test tone on J3 from boot (Hz, 0 = off): for wiring work, `set tone 1000` / `set tone 0`
    uint32_t scc_vol;           // 2.0: SCC level in percent (0 = default, SCC_VOL_DEFAULT): `set sccvol 200` to lift the SCC against the real PSG
    uint32_t msx_ver_seen;      // the machine's own BIOS 002Dh + 1 (1 MSX1, 2 MSX2, 3 MSX2+, 4 turboR; 0 unknown), remembered once seen so turboR mode can still name it
    uint32_t pcm_vol;           // 2.0: turboR PCM level in percent (0 = default, PCM_VOL_DEFAULT): `set pcmvol 350` (2.0.0; the DAC byte alone is quiet next to the PSG)
    uint32_t firmsw;            // turboR: the front "内蔵ソフト" switch of the FS-A1ST/GT (1 = on): read by the firmware as S1990 register 5 bit 6 (1 = on; also mirrored as bit 7 of switched I/O port 41h, device 08h), `set firmsw 1`
    uint32_t slot_exp;          // 2.0.0: bits 1 / 2 = cartridge slot 1 / 2 expanded virtually (p-0 the connector, p-1..p-3 cells for virtual cartridges; `set slotexp`)
    uint32_t cart_cell2[4];     // 2.0.0: user cells 5-8 (same layout as cart_cell; a virtually expanded slot has room for more)
    uint32_t fm;                // 2.0.0: MSX-MUSIC (YM2413): 0 auto (emulate unless the machine has the ROM), 1 the machine's chip, 2 emulate (`set fm`); needs board 2.0 audio
    uint32_t fm_vol;            // FM level in percent (0 = default, FM_VOL_DEFAULT): `set fmvol`
    uint32_t crc;
} settings_t;
extern settings_t settings;
// The 8 user cartridge cells as one array (cart_cell, then cart_cell2).
static inline uint32_t *settings_cart_cell(int i) { return i < 4 ? &settings.cart_cell[i] : &settings.cart_cell2[i - 4]; }
void settings_load(void);       // load or fall back to defaults
bool settings_save(void);
bool settings_reset(void);     // back to the defaults, saved (shipclear)
// Re-read the stored settings through XIP and check their CRC: false means flash reads are corrupted right now.
bool settings_flash_check(void);
