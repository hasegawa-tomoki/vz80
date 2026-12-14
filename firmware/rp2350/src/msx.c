// MSX machine layer for the Sony HB-F1XDJ: slot/mapper tracking, ROM cache, RAM shadow,
// I/O dispatch, interrupt/reset pins, run loop.
#include <string.h>
#include <stdio.h>
#include "msx.h"
#include "z80_mem.h"
#include "bus.h"
#include "vdp.h"
#include "kbd.h"
#include "vzdisk.h"
#include "pins.h"
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/watchdog.h"
#include "hardware/timer.h"
#include "settings.h"
#include "fm.h"
#include "psram.h"
#include "cart.h"
#include "fdc.h"
#include "shelf.h"
#include "audio.h"

z80_t cpu;
msx_state_t msx;
uint8_t msx_ram[65536];
// Mapper segments 0-3 are the SRAM shadow above; 4..63 (optional expansion, see settings.ram_kb) sit in PSRAM.
static inline uint8_t *seg_ptr(unsigned seg) { return seg < 4 ? msx_ram + seg * 0x4000 : (uint8_t *)PSRAM_BASE + (seg - 4) * 0x4000; }
uint8_t *msx_ram_block8(unsigned k) { unsigned nblk = (settings.ram_kb ? settings.ram_kb : 64) * 1024 / 0x2000; k %= nblk; return seg_ptr(k >> 1) + (k & 1) * 0x2000; }
uint8_t *msx_rd[256], *msx_wr[256];

// ---- machine description ----------------------------------------------------------------
enum { K_BUS, K_RAM, K_ROM, K_CART, K_FF };   // K_FF: reads as an empty slot (FFh), writes ignored
static const uint8_t ff_page[256] __attribute__((aligned(4))) = { [0 ... 255] = 0xFF };   // open bus inside a virtual cartridge
typedef struct { uint8_t kind; uint8_t *backing; uint16_t line0; } region_t;   // per (pslot, sslot, 16K page)
// Slot expansion: phys_exp = the machine (HB-F1XDJ: slots 0 and 3); expanded = what the Z80 sees, set at every start.
// settings.slot_exp (bits 1 / 2) expands cartridge slot 1 / 2 virtually: p-0 stays the real cartridge connector (or a
// virtual cartridge mounted over it), p-1..p-3 are empty cells for virtual cartridges, and vz80 emulates that slot's
// secondary slot register itself (nothing is written to FFFFh on the bus: the connector has no such register, 2026-11-12).
static const uint8_t phys_exp[4] = { 1, 0, 0, 1 };
static uint8_t expanded[4] = { 1, 0, 0, 1 }, virt_exp[4];
static inline bool exp_bus(int p) { return expanded[p] && !virt_exp[p]; }   // the machine's own secondary slot register

static uint8_t rom_main[0x8000], rom_sub[0x4000], rom_disk[0x4000];
// The kanji driver and FM-BASIC shadows live in PSRAM (PSRAM_ROMS): 48 KB of SRAM went to the YM2413 emulation (2026-12-08).
// Both are code that runs now and then, and virtual cartridges run from PSRAM all the time.
#define rom_kanji ((uint8_t *)PSRAM_ROMS)
#define rom_fm    ((uint8_t *)(PSRAM_ROMS + 0x8000u))
#define ROM_LINES (( 0x8000 + 0x4000 + 0x8000 + 0x4000 + 0x4000) / 256)
static uint32_t rom_valid[(ROM_LINES + 31) / 32];
static region_t region[4][4][4], model[4][4][4];   // model: as described, before any virtual cartridge

static void describe_machine(void) {
    // default everything to the bus
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) for (int pg = 0; pg < 4; pg++) region[p][s][pg] = (region_t){ K_BUS, NULL, 0 };
    for (int p = 0; p < 4; p++) {
        virt_exp[p] = (uint8_t)(!phys_exp[p] && (p == 1 || p == 2) && (settings.slot_exp >> p & 1));
        expanded[p] = (uint8_t)(phys_exp[p] || virt_exp[p]);
        if (virt_exp[p]) for (int s = 1; s < 4; s++) for (int pg = 0; pg < 4; pg++) region[p][s][pg] = (region_t){ K_FF, NULL, 0 };   // empty cells behind the connector
    }
    uint16_t line = 0;
    #define ROM(p, s, pg, buf, off) do { region[p][s][pg] = (region_t){ K_ROM, (buf) + (off), line }; line += 64; } while (0)
    ROM(0, 0, 0, rom_main, 0x0000); ROM(0, 0, 1, rom_main, 0x4000);              // MAIN ROM 0000-7FFF
    ROM(3, 1, 0, rom_sub, 0x0000);                                             // SUB ROM 0000-3FFF
    ROM(3, 1, 1, rom_kanji, 0x0000); ROM(3, 1, 2, rom_kanji, 0x4000);          // Kanji driver/BASIC 4000-BFFF
    ROM(3, 2, 1, rom_disk, 0x0000);                                            // Disk ROM 4000-7FFF (FDC at 7FF8)
    ROM(3, 3, 1, rom_fm, 0x0000);                                              // FM-BASIC 4000-7FFF
    #undef ROM
    for (int pg = 0; pg < 4; pg++) region[3][0][pg] = (region_t){ K_RAM, NULL, 0 };   // mapper RAM
    // turboR: the Sony MSX-JE (slot 0-3) has no place next to a turboR BIOS with its own Kanji driver: read as an empty slot
    if (settings.machine == 1) for (int pg = 0; pg < 4; pg++) region[0][3][pg] = (region_t){ K_FF, NULL, 0 };
    // turboR firmware set (rom firm): slot 3-3 becomes the Panasonic-mapper firmware, so the HB-F1XDJ's FM-BASIC there is hidden
    if (settings.machine == 1 && settings.rom_ovr[3]) region[3][3][1] = (region_t){ K_FF, NULL, 0 };
    memcpy(model, region, sizeof model);
    memset(rom_valid, 0, sizeof rom_valid);
}
static inline void lines_set(uint16_t line0, unsigned n) { for (unsigned l = line0; l < line0 + n; l++) rom_valid[l >> 5] |= 1u << (l & 31); }

// ---- built-in ROM overrides ---------------------------------------------------------------------
// settings.rom_ovr[role] names a cache entry whose bytes replace what the machine's ROM would give in
// that cell (the lines are marked valid, so the prefetch and the first-touch fill never go to the bus).
// Used for a turboR BIOS set on the HB-F1XDJ; the files must have exactly the cell's size.
enum { OVR_MAIN, OVR_SUB, OVR_KANJI, OVR_FIRM, OVR_N };
static const char *const ovr_name[OVR_N] = { "main", "sub", "kanji", "firm" };
// The turboR firmware ROM (one dump of the whole chip, FS-A1GT 4 MB / FS-A1ST 2 MB; openMSX Panasonic_FS-A1ST/GT.xml,
// MAME msxtr.cpp): the built-in ROMs are 8 KB blocks of it, the rest is the slot 3-3 MegaROM (Cockpit, MSX-JE, MSX-View).
#define FIRM_MAIN    0x50000u   // blocks 40-43: BIOS + BASIC (32 KB)
#define FIRM_SUB     0x70000u   // blocks 56-57: SUB ROM (16 KB)
#define FIRM_KANJI   0x74000u   // blocks 58-61: Kanji driver / BASIC (32 KB)
#define FIRM_TITLE   0x48000u   // blocks 36-37: title ROM (the boot logo), slot 0-3 page 1
#define FIRM_MUSIC   0x7C000u   // blocks 62-63: MSX-MUSIC ROM, slot 0-2 page 1
#define FIRM_MIN     0x80000u   // at least up to the end of those blocks
static int firm_idx(void) {   // shelf entry of a usable firmware ROM, -1 if none
    if (!settings.rom_ovr[OVR_FIRM]) return -1;
    int idx = (int)settings.rom_ovr[OVR_FIRM] - 1; const shelf_ent_t *e = shelf_get(idx);
    return e && e->type != IMG_DISK && e->type != IMG_HDD && e->size >= FIRM_MIN ? idx : -1;
}
static uint8_t rom_ovr_live;   // bit n: role n applied at the last start
static void rom_override_apply(void) {
    rom_ovr_live = 0;
    if (settings.machine != 1) return;   // the turboR BIOS set only makes sense with the turboR ports (E4h.., F4h, 0-3): in MSX2 mode it looped at RST 38h (2026-11-10)
    int firm = firm_idx();
    if (settings.rom_ovr[OVR_FIRM] && firm < 0) printf("rom firm: cache entry %d missing or shorter than %lu bytes\n", (int)settings.rom_ovr[OVR_FIRM] - 1, (unsigned long)FIRM_MIN);
    for (int role = 0; role < OVR_FIRM; role++) {
        uint8_t *buf = role == OVR_MAIN ? rom_main : role == OVR_SUB ? rom_sub : rom_kanji;
        uint32_t size = role == OVR_SUB ? sizeof rom_sub : sizeof rom_main, off = 0;
        uint16_t line0 = role == OVR_MAIN ? model[0][0][0].line0 : role == OVR_SUB ? model[3][1][0].line0 : model[3][1][1].line0;
        int idx = (int)settings.rom_ovr[role] - 1;
        if (firm >= 0) { idx = firm; off = role == OVR_MAIN ? FIRM_MAIN : role == OVR_SUB ? FIRM_SUB : FIRM_KANJI; }   // the firmware ROM wins over single files: a block of it
        else if (settings.rom_ovr[role]) {
            const shelf_ent_t *e = shelf_get(idx);
            if (!e || e->type == IMG_DISK || e->type == IMG_HDD) { printf("rom %s: cache entry %d missing\n", ovr_name[role], idx); continue; }
            if (e->size != size) { printf("rom %s: %s is %lu bytes, the cell takes %lu\n", ovr_name[role], e->path, (unsigned long)e->size, (unsigned long)size); continue; }
        } else continue;
        if (!shelf_read(idx, off, buf, size)) { printf("rom %s: cache read failed\n", ovr_name[role]); continue; }
        lines_set(line0, size / 256); rom_ovr_live |= (uint8_t)(1 << role);
    }
    if (firm >= 0) rom_ovr_live |= 1 << OVR_FIRM;
}
static bool rom_overridden(const uint8_t *backing) {
    return ((rom_ovr_live & 1) && backing >= rom_main && backing < rom_main + sizeof rom_main)
        || ((rom_ovr_live & 2) && backing >= rom_sub && backing < rom_sub + sizeof rom_sub)
        || ((rom_ovr_live & 4) && backing >= rom_kanji && backing < rom_kanji + 0x8000u);
}
bool msx_rom_ovr_uses_shelf(int i) { for (int r = 0; r < OVR_N; r++) if (settings.rom_ovr[r] && (int)settings.rom_ovr[r] - 1 == i) return true; return false; }
void msx_rom_ovr_shelf_deleted(int i) {
    bool ch = false;
    for (int r = 0; r < OVR_N; r++) { uint32_t v = settings.rom_ovr[r]; if (!v) continue; if ((int)v - 1 == i) { settings.rom_ovr[r] = 0; ch = true; } else if ((int)v - 1 > i) { settings.rom_ovr[r] = v - 1; ch = true; } }
    if (ch) settings_save();
}
void msx_rom_ovr_json(void) {
    printf("{\"machine\":%lu,\"live_machine\":%u", (unsigned long)settings.machine, msx.machine);
    for (int r = 0; r < OVR_N; r++) {
        int idx = (int)settings.rom_ovr[r] - 1; const shelf_ent_t *e = idx >= 0 ? shelf_get(idx) : NULL;
        printf(",\"%s\":{\"shelf\":%d,\"path\":\"%s\",\"live\":%s}", ovr_name[r], idx, e ? e->path : "", (rom_ovr_live >> r) & 1 ? "true" : "false");
    }
    printf("}\n");
}

// turboR: the Panasonic switched I/O device 08h (ports 40h-4Fh after writing 08h to 40h). The FS-A1ST/GT firmware selects it
// at boot and reads port 41h: bit 7 = the front "内蔵ソフト" switch (0 = on, settings.firmsw), bit 0 = its own turbo flag
// (written back as 0 = on), bit 2 = 1 (no 5.37 MHz turbo here). Other ports read FFh. (openMSX MSXMatsushita, 2026-11-12)
static bool tr_sw_sel, tr_sw_turbo;
static inline int pslot_of(int pg) { return (msx.ppi_a8 >> (pg * 2)) & 3; }
static inline int sslot_of(int p, int pg) { return expanded[p] ? (msx.sec[p] >> (pg * 2)) & 3 : 0; }
static inline const region_t *region_of(uint16_t a) { int pg = a >> 14, p = pslot_of(pg); return &region[p][sslot_of(p, pg)][pg]; }
static inline bool line_valid(const region_t *r, uint16_t a) { unsigned l = r->line0 + ((a & 0x3FFF) >> 8); return rom_valid[l >> 5] >> (l & 31) & 1; }
// The machine's own MSX version (BIOS 002Dh: 0 MSX1, 1 MSX2, 2 MSX2+, 3 turboR), read from the BIOS shadow once that line has
// been fetched and while no override replaces it; remembered in the settings so the Web UI can name the real machine in
// turboR mode too. Returns 002Dh + 1, 0 = not seen yet (jstatus "msxver", 2026-11-10).
uint32_t msx_version_seen(void) {
    if (settings.machine != 1 && !(rom_ovr_live & 1) && model[0][0][0].kind == K_ROM && model[0][0][0].backing == rom_main && line_valid(&model[0][0][0], 0x002D)) {
        uint32_t v = (uint32_t)rom_main[0x2D] + 1;
        if (v <= 4 && settings.msx_ver_seen != v) { settings.msx_ver_seen = v; settings_save(); }
    }
    return settings.msx_ver_seen;
}
static inline void line_set(const region_t *r, uint16_t a) { unsigned l = r->line0 + ((a & 0x3FFF) >> 8); rom_valid[l >> 5] |= 1u << (l & 31); }

// Rebuild the 256-entry page tables from the slot state.
static void remap(void) {
    for (int pg = 0; pg < 4; pg++) {
        int p = pslot_of(pg); const region_t *r = &region[p][sslot_of(p, pg)][pg];
        uint8_t *rd = NULL, *wr = NULL;
        if (r->kind == K_RAM) rd = wr = seg_ptr(msx.mapper[pg]) - pg * 0x4000;
        for (int sub = 0; sub < 64; sub++) {
            int e = pg * 64 + sub; uint16_t a = (uint16_t)(e << 8);
            if (r->kind == K_ROM) { msx_rd[e] = line_valid(r, a) ? r->backing - pg * 0x4000 : NULL; msx_wr[e] = NULL; }
            else if (r->kind == K_CART) { const uint8_t *q = cart_read_ptr(p, sslot_of(p, pg), a); msx_rd[e] = (uint8_t *)(q ? q : ff_page) - (q ? a : (a & 0xFF00)); msx_wr[e] = NULL; }
            else if (r->kind == K_FF) { msx_rd[e] = (uint8_t *)ff_page - (a & 0xFF00); msx_wr[e] = NULL; }
            else { msx_rd[e] = rd; msx_wr[e] = wr; }
        }
        // Disk ROM: the last 256 bytes of page 1 hold the FDC registers -> always physical.
        if (p == 3 && sslot_of(p, pg) == 2 && pg == 1) { msx_rd[0x7F] = NULL; msx_wr[0x7F] = NULL; }
    }
    // FFxx: the secondary slot register lives at FFFF when page 3 is in an expanded slot.
    if (expanded[pslot_of(3)]) { msx_rd[0xFF] = NULL; msx_wr[0xFF] = NULL; }
}

// ---- FDC access trace (7FF8-7FFF, the WD2793 interface inside the disk ROM page) ------------
#define FDTRACE_N 512    // was 1024: room for the SRAM audio ring, 2026-11-08
static uint32_t fdtrace[FDTRACE_N][2];   // [0] time_us, [1] = addr | val<<16 | rd<<24 | (pc>>? no: pc low 7 bits<<25)
static uint32_t fdtrace_i;
static uint32_t fd_polls, fd_data;   // 7FFF polls and 7FFB data bytes since the last other access (summarised)
static inline void fdtrace_raw(uint32_t key) { fdtrace[fdtrace_i & (FDTRACE_N - 1)][0] = time_us_32(); fdtrace[fdtrace_i & (FDTRACE_N - 1)][1] = key; fdtrace_i++; }
static inline void fdtrace_add(uint16_t a, uint8_t v, bool rd) {
    if (rd && a == 0x7FFF) { fd_polls++; return; }
    if (a == 0x7FFB) { fd_data++; return; }
    if (fd_polls || fd_data) { fdtrace_raw(0xFFFE | (fd_polls << 16)); fdtrace_raw(0xFFFD | (fd_data << 16)); fd_polls = fd_data = 0; }
    uint32_t key = a | ((uint32_t)v << 16) | (rd ? 1u << 24 : 0);
    if (rd && fdtrace_i) {   // identical consecutive status reads collapse into a repeat count (bits 25-31)
        uint32_t *prev = fdtrace[(fdtrace_i - 1) & (FDTRACE_N - 1)];
        if ((prev[1] & 0x1FFFFFF) == key && (prev[1] >> 25) < 127) { prev[1] += 1u << 25; return; }
    }
    fdtrace_raw(key);
}
// Hex dump of a cached ROM (main, sub, kanji, disk, fm) for analysis over the console.
void msx_romhex(const char *name, uint32_t off, uint32_t len) {
    const uint8_t *r = NULL; uint32_t size = 0;
    if (!strcmp(name, "main")) { r = rom_main; size = sizeof rom_main; } else if (!strcmp(name, "sub")) { r = rom_sub; size = sizeof rom_sub; }
    else if (!strcmp(name, "kanji")) { r = rom_kanji; size = 0x8000u; } else if (!strcmp(name, "disk")) { r = rom_disk; size = sizeof rom_disk; }
    else if (!strcmp(name, "fm")) { r = rom_fm; size = 0x4000u; }
    if (!r) { printf("err main|sub|kanji|disk|fm\n"); return; }
    if (off >= size) { printf("err offset\n"); return; }
    if (off + len > size) len = size - off;
    for (uint32_t i = 0; i < len; i += 32) { printf("%04lx:", (unsigned long)(off + i)); for (uint32_t k = 0; k < 32 && i + k < len; k++) printf(" %02x", r[off + i + k]); printf("\n"); }
}
void msx_fdtrace_reset(void) { fdtrace_i = 0; fd_polls = fd_data = 0; }
void msx_fdtrace_print(int n) {
    uint32_t total = fdtrace_i; if (n <= 0 || (uint32_t)n > FDTRACE_N) n = 64; if ((uint32_t)n > total) n = (int)total;
    printf("fdtrace: %lu accesses\n", (unsigned long)total);
    uint32_t t0 = fdtrace[(total - n) & (FDTRACE_N - 1)][0];
    for (uint32_t i = total - n; i < total; i++) {
        uint32_t t = fdtrace[i & (FDTRACE_N - 1)][0], w = fdtrace[i & (FDTRACE_N - 1)][1];
        if ((w & 0xFFFF) == 0xFFFE) printf("%8lu    [%lu polls of 7FFF]\n", (unsigned long)(t - t0), (unsigned long)(w >> 16));
        else if ((w & 0xFFFF) == 0xFFFD) printf("%8lu    [%lu data bytes via 7FFB]\n", (unsigned long)(t - t0), (unsigned long)(w >> 16));
        else printf("%8lu %s %04lx %02lx%s%lu\n", (unsigned long)(t - t0), (w >> 24) & 1 ? "rd" : "wr", (unsigned long)(w & 0xFFFF), (unsigned long)((w >> 16) & 0xFF), (w >> 25) ? " x" : "", (unsigned long)((w >> 25) + 1));
    }
}
// ---- slow paths ----------------------------------------------------------------------------
static uint8_t rom_fill(const region_t *r, uint16_t a) {
    uint16_t base = (uint16_t)(a & 0xFF00);
    uint8_t *dst = r->backing + (base & 0x3FFF);
    for (int i = 0; i < 256; i++) dst[i] = bus_mem_read((uint16_t)(base + i));
    if (bus_faulted()) return dst[a & 0xFF];
    line_set(r, a); msx.rom_fills++;
    msx_rd[a >> 8] = r->backing - (a >> 14) * 0x4000;
    return dst[a & 0xFF];
}

static uint8_t slow_read(uint16_t a, bool m1) {
    if (a >= 0xFF00) {
        int p = pslot_of(3);
        if (a == 0xFFFF && expanded[p]) return (uint8_t)~msx.sec[p];
        const region_t *r = &region[p][sslot_of(p, 3)][3];
        if (r->kind == K_RAM) return seg_ptr(msx.mapper[3])[a & 0x3FFF];
        if (r->kind == K_CART) { const uint8_t *q = cart_read_ptr(p, sslot_of(p, 3), a); return q ? *q : 0xFF; }
        if (r->kind == K_FF) return 0xFF;
    }
    const region_t *r = region_of(a);
    if (r->kind == K_FF) return 0xFF;
    if (r->kind == K_ROM && !(a >= 0x7F00 && a <= 0x7FFF && r->backing == rom_disk)) return rom_fill(r, a);
    if (a >= 0x7FF8 && r->kind == K_ROM && r->backing == rom_disk) { uint8_t v; fdc_read(a, &v); fdtrace_add(a, v, true); return v; }
    return m1 ? bus_m1(a) : bus_mem_read(a);
}
uint8_t __not_in_flash_func(msx_rd_slow)(uint16_t a)    { return slow_read(a, false); }
uint8_t __not_in_flash_func(msx_fetch_slow)(uint16_t a) { return slow_read(a, true); }

void __not_in_flash_func(msx_wr_slow)(uint16_t a, uint8_t v) {
    if (a >= 0xFF00) {
        int p = pslot_of(3);
        if (a == 0xFFFF && expanded[p]) { msx.sec[p] = v; if (!virt_exp[p]) bus_mem_write(a, v); remap(); return; }
        const region_t *r = &region[p][sslot_of(p, 3)][3];
        if (r->kind == K_RAM) { seg_ptr(msx.mapper[3])[a & 0x3FFF] = v; return; }
    }
    { const region_t *r = region_of(a); if (r->kind == K_FF) return;
      if (r->kind == K_CART) { int ps = pslot_of(a >> 14), ss = sslot_of(ps, a >> 14); cart_observe(ps, ss, a, v); if (cart_write(ps, ss, a, v)) remap(); return; }
      if (a >= 0x7FF8 && r->kind == K_ROM && r->backing == rom_disk) { fdtrace_add(a, v, false); fdc_write(a, v); return; } }   // virtual cartridge: mapper registers, never the bus; FDC window: fdc.c
    bus_mem_write(a, v);     // ROM (no effect), MMIO, cartridges
}

// Virtual cartridge in slot cell (p, s): pages in `mask` come from cart.c, the rest is what the model says.
void msx_set_cart_pages(int p, int s, uint8_t mask) {
    if (p < 0 || p > 3 || s < 0 || s > 3) return;
    // turboR: 0-3 is the title ROM cell (page 1); the HB-F1XDJ's MSX-JE behind it stays hidden on the other pages
    for (int pg = 0; pg < 4; pg++) region[p][s][pg] = (mask >> pg) & 1 ? (region_t){ K_CART, NULL, 0 } : (settings.machine == 1 && p == 0 && s == 3) ? (region_t){ K_FF, NULL, 0 } : model[p][s][pg];
    remap();
}
bool msx_running(void) { return msx.running; }
// Expanded as far as mounting is concerned: the machine's own expanded slots plus the virtually expanded ones in the
// settings (a change applies to the Z80 at the next start, but cells can be mounted / ejected right away).
bool msx_slot_expanded(int p) { return p >= 0 && p <= 3 && (phys_exp[p] || ((p == 1 || p == 2) && (settings.slot_exp >> p & 1))); }
bool msx_slot_virt_expanded(int p) { return msx_slot_expanded(p) && !phys_exp[p]; }
bool msx_slot_exp_restart_needed(void) { for (int p = 1; p <= 2; p++) if ((virt_exp[p] != 0) != msx_slot_virt_expanded(p)) return true; return false; }   // settings.slot_exp changed since the start
uint8_t msx_disk_rom_slotid(void) {
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) if (model[p][s][1].kind == K_ROM && model[p][s][1].backing == rom_disk) return expanded[p] ? (uint8_t)(0x80 | p | (s << 2)) : (uint8_t)p;
    return 0xFF;
}
void msx_restart(void) { msx_stop(); msx.started = false; msx_resume(); }

// ---- I/O trace ring ------------------------------------------------------------------------
#define IOTRACE_N 512    // was 2048: SRAM ran out (copy-to-RAM image), 2026-11-07; 512 since the audio ring moved to SRAM
static uint32_t iotrace[IOTRACE_N][2];   // [0] = time_us, [1] = port | value<<8 | rd<<16 | (pc<<17 & ...)
static uint32_t iotrace_i; static bool iotrace_frozen, iotrace_freeze_en; static uint32_t iotrace_rep;
static uint32_t iotrace_skip_mask;   // bit n set: do not record port 0x98+n (n < 32)
static int iotrace_trig_lo = -1, iotrace_trig_hi = -1, iotrace_trig_after = -1, iotrace_trig_len = 200;   // freeze N entries after `out 99,lo; out 99,hi`
static inline void iotrace_add(uint16_t port, uint8_t v, bool rd) {
    if (iotrace_frozen) return;
    if ((uint8_t)(port - 0x98) < 32 && (iotrace_skip_mask >> (uint8_t)(port - 0x98) & 1)) return;
    // Freeze once the BIOS "wait for VDP command" poll loop (out 99,02 / out 99,8F / in 99 /
    // out 99,00 / out 99,8F) has repeated 50 times: the ring then holds what led up to it.
    static const uint32_t pat[5] = { 0x99 | 0x02 << 16, 0x99 | 0x8F << 16, 0x99 | 1u << 24, 0x99 | 0x00 << 16, 0x99 | 0x8F << 16 };
    uint32_t key = (port & 0xFF) | (rd ? 1u << 24 : (uint32_t)v << 16);
    static uint32_t pi;
    if (iotrace_freeze_en && key == pat[pi]) { if (++pi == 5) { pi = 0; if (++iotrace_rep >= 50) { iotrace_frozen = true; return; } } }
    else { pi = key == pat[0] ? 1 : 0; iotrace_rep = 0; }
    iotrace[iotrace_i & (IOTRACE_N - 1)][0] = time_us_32();
    iotrace[iotrace_i & (IOTRACE_N - 1)][1] = port | ((uint32_t)v << 16) | (rd ? 1u << 24 : 0) | ((uint32_t)(z80_io_pc & 0x7F) << 25);
    iotrace_i++;
    if (iotrace_trig_after >= 0) { if (--iotrace_trig_after < 0) iotrace_frozen = true; }
    else if (iotrace_trig_lo >= 0 && !rd && (port & 0xFF) == 0x99) {
        static int prev = -1;
        if (prev == iotrace_trig_lo && v == iotrace_trig_hi) iotrace_trig_after = iotrace_trig_len;
        prev = v;
    }
}
void msx_iotrace_reset(void) { iotrace_i = 0; iotrace_frozen = false; iotrace_rep = 0; iotrace_trig_after = -1; }
void msx_iotrace_trigger(int lo, int hi, int after) { iotrace_trig_lo = lo; iotrace_trig_hi = hi; iotrace_trig_len = after > 0 ? after : 200; iotrace_trig_after = -1; iotrace_frozen = false; }
void msx_iotrace_skip(uint32_t mask) { iotrace_skip_mask = mask; }
void msx_iotrace_freeze(bool en) { iotrace_freeze_en = en; iotrace_frozen = false; iotrace_rep = 0; }
void msx_iotrace_dump(unsigned n, unsigned skip) {
    printf("iotrace: %lu accesses, %s\n", (unsigned long)iotrace_i, iotrace_frozen ? "frozen (loop detected)" : "recording");
    if (n + skip > IOTRACE_N) n = IOTRACE_N - skip; if (n + skip > iotrace_i) n = iotrace_i > skip ? iotrace_i - skip : 0;
    uint32_t end = iotrace_i - skip;
    uint32_t t0 = iotrace[(end - n) & (IOTRACE_N - 1)][0];
    for (unsigned k = end - n; k < end; k++) {
        uint32_t *e = iotrace[k & (IOTRACE_N - 1)];
        printf("%8lu us %s %04lx %02lx\n", (unsigned long)(e[0] - t0), (e[1] >> 24 & 1) ? "in " : "out", e[1] & 0xFFFF, (e[1] >> 16) & 0xFF);
    }
}

// ---- turboR layer -----------------------------------------------------------------------------
// With settings.machine == 1 the ports the HB-F1XDJ has nothing on are answered here instead of the
// bus: the S1990 system controller (E4h index / E5h data: register 6 = CPU select and DRAM mode, as
// CHGCPU/GETCPU use it; the "DRAM mode" needs nothing from us, the BIOS cells are in SRAM already),
// the 16-bit free-running timer at E6h/E7h (3579545 / 14 Hz, a write to E6h clears it), the PCM
// ports A4h/A5h (DAC byte and the 15.75 kHz sample flag; the sound itself is for the 2.0 board's
// audio output, later) and the pause/LED register A7h.
#define TR_TIMER_HZ 255682u
static struct { uint8_t idx, cpu, pcm_status, pcm_dac; uint64_t timer0; uint32_t pcm_ref_us; } tr;
// MSX-MIDI timer of the FS-A1GT: 8253 counter 2 (EEh, control word EFh; clock 4 MHz) sets an interrupt latch on every
// period. The latch reads back as DSR (E9h bit 7), a write to EAh clears it, and the 8251's DTR (command bit 1) lets it
// reach /INT. The GT's FM BASIC paces PLAY with it (hook H.MDTM, FF93h) instead of the vertical blank: without the
// timer its music queue never moved (PLAY returned Ok in silence, a longer string waited for ever, 2026-12-08).
// Only the timer is here: the UART sends into nothing and never receives.
static struct { uint8_t cmd, rw, lsb; bool want_mode, second, run, flag; uint16_t count; uint32_t period_us, next_us; } midi;
static void midi_reset(void) { memset(&midi, 0, sizeof midi); midi.want_mode = true; }
static void midi_wr(uint8_t p, uint8_t v) {
    switch (p) {
        case 0xE9:                                               // 8251: one mode byte after a reset, then commands
            if (midi.want_mode) { midi.want_mode = false; break; }
            if (v & 0x40) { midi.want_mode = true; midi.cmd = 0; break; }   // internal reset
            midi.cmd = v; break;
        case 0xEA: case 0xEB: midi.flag = false; break;          // timer interrupt latch reset
        case 0xEF:
            if ((v >> 6) != 2) break;                            // counters 0 / 1: baud rate, not modelled
            if (!(v & 0x30)) break;                              // counter latch command
            midi.rw = (v >> 4) & 3; midi.second = false; midi.run = false; break;
        case 0xEE: {
            if (midi.rw == 3 && !midi.second) { midi.lsb = v; midi.second = true; break; }
            uint32_t n = midi.rw == 1 ? v : midi.rw == 2 ? (uint32_t)v << 8 : (uint32_t)v << 8 | midi.lsb;
            midi.second = false; if (!n) n = 0x10000;
            midi.count = (uint16_t)n; midi.period_us = (n + 2) / 4; if (midi.period_us < 200) midi.period_us = 200;   // 4 MHz clock; floor: no interrupt storm from an odd value
            midi.next_us = time_us_32() + midi.period_us; midi.run = true; break;
        }
        default: break;
    }
}
static inline bool midi_irq(void) {
    if (!midi.run) return false;
    uint32_t now = time_us_32();
    if ((int32_t)(now - midi.next_us) >= 0) {
        midi.flag = true; midi.next_us += midi.period_us;
        if ((int32_t)(now - midi.next_us) >= 0) midi.next_us = now + midi.period_us;   // fell behind (stopped CPU): no burst
    }
    if (midi.flag && (midi.cmd & 0x02)) { return true; }
    return false;
}
// Port F4h: the MSX2+/turboR boot-flag latch. The BIOS reads it first thing: bit 7 set = warm boot (skip the RAM
// search, the hook table, the logo); it then writes 80h. The HB-F1XDJ has nothing at F4h, so the bus read FFh and a
// turboR BIOS went the warm way into an FFh hook table (RST 38h loop, 2026-11-10). tr_f4 is declared above (tr_reset).
static uint8_t tr_f4;   // (declared here too for tr_reset; see the comment below)
// Every reset is a cold boot here: with the latch kept (80h, as on the real machine) the BIOS's warm path ended in
// the RST 38h loop again (04:14) - something it expects to survive a reset does not in this setup (not analysed).
// Boot logo hold (turboR mode). When the title ROM has drawn the logo and returned, the SUB ROM (in Z80 mode)
// spins an empty loop (3 x 65536 rounds of DEC HL / LD A,L / OR H / JR NZ, DJNZ around it: 5.1 M T-states,
// 1.65 s on the real machine) before the screen is cleared. At speed Max that loop is over at once and the
// logo is gone before it can be seen. So after a switch from the R800 back to the Z80 (there are two before
// the loop: counting switches does not find it) msx_service looks for that loop under the program
// counter, and paces at 3.58 MHz for as long as the CPU stays in it. Once per reset.
#define LOGO_SEEK_T 8000000u   // how long after a switch the loop is looked for (a later switch starts over)
#define LOGO_LEAVE_T 30000u    // out of the loop for this long (longer than an interrupt): the hold is over
static uint8_t logo_hold;      // 0 idle, 1 switch seen (msx_service takes the cycle origin), 2 seeking, 3 holding, 4 done
static uint8_t logo_seeks;     // switches looked at since the reset (a ROM without the loop: give up after 8)
static uint32_t logo_c0;       // seeking: cycle count at the switch; holding: when the loop was last seen
static bool logo_loop_at(uint16_t pc) {   // is pc one of the four instructions of the inner loop?
    static const uint8_t sig[7] = { 0x2B, 0x7D, 0xB4, 0x20, 0xFB, 0x10, 0xF9 };
    for (uint16_t base = pc; base != (uint16_t)(pc - 4); base--) {
        int i = 0;
        for (; i < 7; i++) { uint16_t a = (uint16_t)(base + i); const uint8_t *q = msx_rd[a >> 8]; if (!q || q[a] != sig[i]) break; }
        if (i == 7) return true;
    }
    return false;
}
static void tr_reset(void) { logo_hold = 0; logo_seeks = 0; tr.idx = 0; tr.cpu = 0x60; tr.pcm_status = 0; tr.pcm_dac = 0x80; tr.timer0 = time_us_64(); tr.pcm_ref_us = time_us_32(); tr_f4 = 0; midi_reset(); }
static inline uint16_t tr_timer(void) { return (uint16_t)(((time_us_64() - tr.timer0) * TR_TIMER_HZ) / 1000000ull); }
static uint8_t tr_reg_read(uint8_t reg) {
    switch (reg & 15) {
        case 5:  return settings.firmsw ? 0x40 : 0x00;   // bit 6: the front firmware switch of the FS-A1ST/GT (1 = built-in software on; openMSX MSXS1990 / blueMSX / MAME agree, 2026-11-12)
        case 6:  return tr.cpu;
        case 13: return 0x03;
        case 14: return 0x2F;
        case 15: return 0x8B;
        default: return 0xFF;
    }
}
static inline uint8_t tr_io_rd(uint8_t p) {
    switch (p) {
        case 0xE4: return tr.idx;
        case 0xE5: return tr_reg_read(tr.idx);
        case 0xE6: return (uint8_t)tr_timer();
        case 0xE7: return (uint8_t)(tr_timer() >> 8);
        case 0xF4: return tr_f4;
        case 0xA4: {                 // A/D converter (silence, 80h) with the 15.75 kHz sample counter in bits 0-1: software waits
                                     // `in a,(A4h); and 3; jr z` for it to leave 0 after each sample write (Fray, 2026-11-10)
            uint32_t t = (time_us_32() - tr.pcm_ref_us) / 63;
            return (uint8_t)(0x80 | (t > 3 ? 3 : t));
        }
        // MSX-MIDI of the FS-A1GT (8251 UART at E8h/E9h, 8253 timer at ECh..EFh). The turboR BIOS polls the UART status
        // in its interrupt handler (E9h bit 1 = RxRDY, bit 7 = DSR) and calls the MIDI hooks when they are set: an open
        // bus (FFh) made it loop there before the first VDP write (2026-11-10). Answer "idle UART, nothing received".
        case 0xE8: return 0x00;      // UART data: nothing
        case 0xE9: return (uint8_t)(0x05 | (midi.flag ? 0x80 : 0));   // UART status: TxRDY | TxEMPTY, no RxRDY; DSR = the timer interrupt latch
        case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: return 0x00;
        case 0xA5: return (uint8_t)((tr.pcm_status & 0x1E) | ((uint32_t)(time_us_32() - tr.pcm_ref_us) >= 63 ? 1 : 0));   // bit 0: next 1/15750 s sample slot reached
        case 0xA7: return 0x00;      // bit 0: pause switch
        default: return 0xFF;
    }
}
static inline void tr_io_wr(uint8_t p, uint8_t v) {
    switch (p) {
        case 0xE4: tr.idx = v; break;
        case 0xE5: if ((tr.idx & 15) == 6) { if (logo_hold <= 2 && !(tr.cpu & 0x20) && (v & 0x20) && logo_seeks < 8) logo_hold = 1; tr.cpu = v & 0x60; } break;
        case 0xE6: tr.timer0 = time_us_64(); break;
        case 0xA4: tr.pcm_dac = v; tr.pcm_ref_us = time_us_32(); if (tr.pcm_status & 0x02) audio_pcm_set(v); break;   // sample out (board 2.0 audio), restarts the sample clock
        case 0xA5: tr.pcm_status = v & 0x1F; break;
        case 0xF4: tr_f4 = v; break;
        case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: midi_wr(p, v); break;   // MSX-MIDI: the timer only (midi_wr)
        default: break;              // E7, A7 (LEDs)
    }
}
uint8_t msx_tr_cpu(void) { return tr.cpu; }
void msx_tr_set_reg(uint8_t reg, uint8_t v) { if ((reg & 15) == 6) tr.cpu = v & 0x60; }
void msx_tr_json(void) {
    printf("{\"machine\":%u,\"idx\":%u,\"cpu\":\"%s\",\"mode\":\"%s\",\"reg6\":%u,\"timer\":%u,\"pcm_status\":%u,\"pcm_dac\":%u}\n",
           msx.machine, tr.idx, (tr.cpu & 0x20) ? "z80" : "r800", (tr.cpu & 0x40) ? "rom" : "dram", tr.cpu, tr_timer(), tr.pcm_status, tr.pcm_dac);
}

// ---- I/O ----------------------------------------------------------------------------------
static uint32_t vdp_last_us;
// One minimum interval between any two VDP port accesses, whatever the screen mode or display state
// (per-mode gaps were tried: the display-off one lost bytes at 3 us and bought ~40 % on screen
// initialisation only, so it went).
static inline void vdp_pace(void) {
    uint32_t gap = msx.vdp_gap_us;
    if (gap) { while ((uint32_t)(time_us_32() - vdp_last_us) < gap) tight_loop_contents(); }
}
// The gap runs from the end of the access on the bus, not from the moment it was posted: a write only queues its
// words, and when the cycle is stretched after that (an interrupt between the words, /WAIT) the next access came too
// soon after its trailing edge and the VDP dropped a byte (VDPT.COM: 3..8 of 262144 at 150 MHz, 2026-12-16).
static inline void vdp_done_wr(void) { bus_wait_done(); vdp_last_us = time_us_32(); }
static inline void vdp_done_rd(void) { vdp_last_us = time_us_32(); }   // a read returns once its data was sampled

static inline uint8_t io_rd_impl(uint16_t port) {
    uint8_t p = (uint8_t)port, v;
    switch (p) {
        case 0x98: vdp_pace(); v = bus_io_read(port); vdp_done_rd(); vdp_observe_read(p, v); return v;
        case 0x99: vdp_pace(); v = bus_io_read(port); vdp_done_rd(); vdp_observe_read(p, v); return v;
        case 0xA8: return msx.ppi_a8;
        case 0xFC: case 0xFD: case 0xFE: case 0xFF:   // emulated mapper: unused upper bits read as 1 (as on the real chips)
            if (msx.ram_segs > 4) return (uint8_t)(msx.mapper[p - 0xFC] | ~msx.seg_mask);
            return bus_io_read(port);
        case 0xA9: v = bus_io_read(port); return (uint8_t)(v & ~kbd_row_mask());
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C:
            if (tr_sw_sel && msx.machine == 1) {   // turboR: the Panasonic switched device 08h (front switch, turbo flag)
                if (p == 0x40) return 0xF7;
                if (p == 0x41) return (uint8_t)((settings.firmsw ? 0x7F : 0xFF) & (tr_sw_turbo ? 0xFE : 0xFF));
                return 0xFF;
            }
            if (vzdisk_io_rd(p, &v)) return v;
            return bus_io_read(port);
        case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: case 0xA4: case 0xA5: case 0xA7: case 0xF4:
            if (msx.machine == 1) return tr_io_rd(p);
            return bus_io_read(port);
        default: return bus_io_read(port);
    }
}
// Keyboard matrix watch (`kbd`): which PPI rows the software reads and whether it ever saw the "1" key (row 0 bit 1 low) -
// to tell if a disk ROM looks at the boot keys at all (Nextor's DOS 1 mode key, 2026-11-10). Row = low nibble of port AAh.
static struct { uint8_t row; uint32_t rows[16], key1_low, key1_first_ms, key1_last_ms, row0_vals[8]; } kbdw;
static inline void kbdw_read(uint8_t v) {
    kbdw.rows[kbdw.row & 15]++;
    if ((kbdw.row & 15) == 0) {
        kbdw.row0_vals[(kbdw.row0_vals[7]++) % 7] = v;   // last 7 values seen (slot 7 is the write index)
        if (!(v & 2)) { kbdw.key1_low++; kbdw.key1_last_ms = to_ms_since_boot(get_absolute_time()); if (!kbdw.key1_first_ms) kbdw.key1_first_ms = kbdw.key1_last_ms; }
    }
}
void msx_kbd_watch_print(bool reset) {
    printf("kbd rows:"); for (int i = 0; i < 11; i++) printf(" %lu", (unsigned long)kbdw.rows[i]);
    printf(" | key1 low %lu (first %lu ms, last %lu ms) | row0 last:", (unsigned long)kbdw.key1_low, (unsigned long)kbdw.key1_first_ms, (unsigned long)kbdw.key1_last_ms);
    for (int i = 0; i < 7; i++) printf(" %02lx", (unsigned long)kbdw.row0_vals[i]);
    printf("\n"); if (reset) memset(&kbdw, 0, sizeof kbdw);
}
uint8_t __not_in_flash_func(msx_io_rd)(uint16_t port) { uint8_t v = io_rd_impl(port); if ((uint8_t)port == 0xA9) kbdw_read(v); iotrace_add(port, v, true); return v; }

// MSX-MUSIC (YM2413, ports 7C/7D): the chip needs 12 cycles after an address write and 84 cycles after a
// data write before the next access. Real software has those delays in Z80 cycles; here a paced chunk (and
// the Max mode) runs them at core speed, so the gaps are enforced in real time like the VDP gap.
static uint32_t opll_last_us; static uint8_t opll_last_gap;
static inline void opll_pace(uint8_t next_gap_us) {
    while ((uint32_t)(time_us_32() - opll_last_us) < opll_last_gap) tight_loop_contents();
    opll_last_us = time_us_32(); opll_last_gap = next_gap_us;
}
void __not_in_flash_func(msx_io_wr)(uint16_t port, uint8_t v) {
    uint8_t p = (uint8_t)port;
    iotrace_add(port, v, false);
    if (p == 0xAA) kbdw.row = v & 15; else if (p == 0xAB && !(v & 0x80) && ((v >> 1) & 7) < 4) { uint8_t b = (v >> 1) & 7; kbdw.row = (uint8_t)((kbdw.row & ~(1u << b)) | ((v & 1) << b)); }   // row select via port C, or its bit set/reset
    switch (p) {
        case 0x7C: if (fm_emulated()) { fm_io_write(p, v); return; } opll_pace(4); bus_io_write(port, v); return;    // OPLL register address: >= 12 cycles (3.4 us) before the data
        case 0x7D: if (fm_emulated()) { fm_io_write(p, v); return; } opll_pace(24); bus_io_write(port, v); return;   // OPLL data: >= 84 cycles (23.5 us) before the next access
        case 0x98: vdp_pace(); bus_io_write(port, v); vdp_done_wr(); vdp_observe_write(p, v); return;
        case 0x99: case 0x9A: case 0x9B: vdp_pace(); bus_io_write(port, v); vdp_done_wr(); vdp_observe_write(p, v); return;
        case 0xA8: msx.ppi_a8 = v; bus_io_write(port, v); remap(); return;
        case 0xAA: bus_io_write(port, v); kbd_row_select(v & 0x0F); return;
        case 0xFC: case 0xFD: case 0xFE: case 0xFF: msx.mapper[p - 0xFC] = v & msx.seg_mask; bus_io_write(port, v); remap(); return;
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: case 0x48:
            if (msx.machine == 1) {
                if (p == 0x40) tr_sw_sel = v == 0x08;   // device select; the vz80 disk port keeps its own id below
                else if (tr_sw_sel) { if (p == 0x41) tr_sw_turbo = (v & 1) == 0; return; }
            }
            if (vzdisk_io_wr(p, v)) return;
            bus_io_write(port, v); return;
        case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF: case 0xA4: case 0xA5: case 0xA7: case 0xF4:
            if (msx.machine == 1) { tr_io_wr(p, v); return; }
            bus_io_write(port, v); return;
        default: bus_io_write(port, v); return;
    }
}

void msx_midi_print(void) { printf("midi timer: run %d count %u period %lu us flag %d cmd %02x (int %s)\n", midi.run, midi.count, (unsigned long)midi.period_us, midi.flag, midi.cmd, (midi.cmd & 2) ? "on" : "off"); }
uint8_t __not_in_flash_func(msx_int_ack)(uint16_t pc) { msx.ints++; return bus_int_ack(pc); }

static bool pace_armed;   // standard-speed pacing origin valid (see pace())
// ---- control -------------------------------------------------------------------------------
void msx_init(void) {
    describe_machine();
    z80_reset(&cpu);
    msx.vdp_gap_us = settings.vdp_gap_us;
    msx.refresh_us = settings.refresh_us; msx.speed = settings.speed;
    msx.mapper[0] = 3; msx.mapper[1] = 2; msx.mapper[2] = 1; msx.mapper[3] = 0;
    msx.ram_segs = 4; msx.seg_mask = 3;
    remap();
    vdp_init(); kbd_init();
    msx_autostart_init();
}

void msx_map_flat(void) {
    msx_stop();
    for (int p = 0; p < 256; p++) { msx_rd[p] = msx_ram; msx_wr[p] = msx_ram; }
}

// The real PPI, mapper and secondary slot registers keep their own state: mirror it.
// Secondary registers are read through FFFF with page 3 temporarily switched to each
// expanded primary slot (the same trick the BIOS uses).
// We cannot pulse the machine's /RESET, so before a Z80 reset put the slot hardware into its power-on
// state ourselves: PPI A8 = 0 (slot 0 in every page) and secondary slot register 0 in every expanded slot.
static void reset_slot_hardware(void) {
    for (int p = 0; p < 4; p++) {
        if (virt_exp[p]) { msx.sec[p] = 0; continue; }   // our own register: power-on state
        if (!expanded[p]) continue;
        bus_io_write(0xA8, (uint8_t)(p << 6)); bus_mem_write(0xFFFF, 0x00);
    }
    bus_io_write(0xA8, 0x00);
    bus_drain();
}
// The RP restarting is not a machine reset: the VDP keeps whatever the last program set up. A program that
// used the line interrupt (VGMPlay: R#0 IE1 with R#19) left the VDP asserting /INT for good (S#1 is never
// read by the BIOS), and the freshly started BIOS drowned in interrupts (screen full of garbage, 2026-11-07).
// Do what a hardware reset does to the VDP's interrupt state: both enables off, both flags read.
static void vdp_quiet(void) {
    bus_io_write(0x99, 0x00); sleep_us(8); bus_io_write(0x99, 0x80);          // R#0 = 0: IE1 off
    sleep_us(8); bus_io_write(0x99, 0x00); sleep_us(8); bus_io_write(0x99, 0x81);   // R#1 = 0: IE0 off (the BIOS sets it up again)
    sleep_us(8); bus_io_write(0x99, 0x01); sleep_us(8); bus_io_write(0x99, 0x8F);   // R#15 = 1: S#1
    sleep_us(8); (void)bus_io_read(0x99);                                             // read S#1: line flag cleared
    sleep_us(8); bus_io_write(0x99, 0x00); sleep_us(8); bus_io_write(0x99, 0x8F);   // R#15 = 0: S#0
    sleep_us(8); (void)bus_io_read(0x99);                                             // read S#0: frame flag cleared
    bus_drain();
}
// Pull every ROM the machine model knows about into the line cache in one go (~110 KiB, ~0.2 s) so
// that no first-touch bus fetches are left for later (each costs ~0.4 ms of stalled Z80 time).
// Each ROM is reachable only while its slot is selected: page 3 stays on the primary slot being
// read so that the secondary slot register (FFFF) of that slot is writable.
static void prefetch_roms(void) {
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) for (int pg = 0; pg < 4; pg++) {
        const region_t *r = &region[p][s][pg];
        if (r->kind != K_ROM) continue;
        uint8_t a8 = (uint8_t)((p << (pg * 2)) | (p << 6));               // page pg and page 3 -> primary p
        bus_io_write(0xA8, a8);
        if (exp_bus(p)) bus_mem_write(0xFFFF, (uint8_t)(s << (pg * 2)));   // page pg -> secondary s (others 0)
        for (uint32_t line = 0; line < 64; line++) {
            uint16_t base = (uint16_t)((pg << 14) | (line << 8));
            if (r->backing == rom_disk && base >= 0x7F00) continue;           // FDC registers, never cache
            if (rom_valid[(r->line0 + line) >> 5] >> ((r->line0 + line) & 31) & 1) continue;
            uint8_t *dst = r->backing + (line << 8);
            for (int i = 0; i < 256; i++) dst[i] = bus_mem_read((uint16_t)(base + i));
            if (bus_faulted()) return;
            rom_valid[(r->line0 + line) >> 5] |= 1u << ((r->line0 + line) & 31); msx.rom_fills++;
        }
        if (exp_bus(p)) bus_mem_write(0xFFFF, 0);
    }
    bus_drain();
}
// Re-read every cached ROM line from the machine and compare (Z80 stopped). Returns the number of
// lines that differ; with fix, the cache takes the fresh copy. Diagnoses bus-read corruption.
uint32_t msx_rom_check(bool fix, uint32_t *bytes_out) {
    if (msx.running || !bus_enabled()) return 0xFFFFFFFFu;
    uint32_t lines_bad = 0, bytes = 0; uint8_t a8 = bus_io_read(0xA8);
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) for (int pg = 0; pg < 4; pg++) {
        const region_t *r = &region[p][s][pg];
        if (r->kind != K_ROM || rom_overridden(r->backing)) continue;
        bus_io_write(0xA8, (uint8_t)((p << (pg * 2)) | (p << 6)));
        if (exp_bus(p)) bus_mem_write(0xFFFF, (uint8_t)(s << (pg * 2)));
        for (uint32_t line = 0; line < 64; line++) {
            uint16_t base = (uint16_t)((pg << 14) | (line << 8));
            if (r->backing == rom_disk && base >= 0x7F00) continue;
            if (!(rom_valid[(r->line0 + line) >> 5] >> ((r->line0 + line) & 31) & 1)) continue;
            uint8_t *dst = r->backing + (line << 8); uint8_t tmp[256]; int diff = 0;
            for (int i = 0; i < 256; i++) { tmp[i] = bus_mem_read((uint16_t)(base + i)); if (tmp[i] != dst[i]) diff++; }
            if (bus_faulted()) return 0xFFFFFFFFu;
            if (diff) { lines_bad++; bytes += diff; printf("rom %d-%d page %d line %02lx: %d bytes differ (e.g. %04x cache %02x bus %02x)\n", p, s, pg, (unsigned long)line, diff,
                        base, dst[0], tmp[0]); if (fix) memcpy(dst, tmp, 256); }
        }
        if (exp_bus(p)) bus_mem_write(0xFFFF, 0);
    }
    // restore the machine's slot state
    for (int p = 0; p < 4; p++) { if (!exp_bus(p)) continue; bus_io_write(0xA8, (uint8_t)((a8 & 0x3F) | (p << 6))); bus_mem_write(0xFFFF, msx.sec[p]); }
    bus_io_write(0xA8, a8); bus_drain();
    if (bytes_out) *bytes_out = bytes;
    return lines_bad;
}
// ---- slot scan --------------------------------------------------------------------------------
// Probe the real slot hardware (Z80 stopped): expansion of each primary slot (FFFF read-back), then a
// few bytes of every (slot, subslot, page) cell. A cell that reads all FF is empty (floating bus);
// "AB" at the page start is a ROM header; pages 0 and 3 also get a write/read-back test for RAM
// (pages 1/2 are never written: MegaROM bank registers live there). Runs at every MSX start; the
// result feeds the slot map (Web UI) and the check before a virtual cartridge takes a cell.
enum { SK_NONE, SK_EMPTY, SK_RAM, SK_ROM, SK_DATA, SK_ZERO };
static uint8_t scan_exp[4], scan_kind[4][4][4], scan_head[4][4][4][32]; static bool scanned;
static const char *model_name(int p, int s, int pg) {
    const region_t *r = &model[p][s][pg];
    if (r->kind == K_RAM) return "ram";
    if (r->kind == K_FF) return "hidden";
    if (r->kind != K_ROM) return "";
    if (r->backing >= rom_main && r->backing < rom_main + sizeof rom_main) return pg == 0 ? "bios" : "basic";
    if (r->backing >= rom_sub && r->backing < rom_sub + sizeof rom_sub) return "sub";
    if (r->backing >= rom_kanji && r->backing < rom_kanji + 0x8000u) return "kanji";
    if (r->backing >= rom_disk && r->backing < rom_disk + sizeof rom_disk) return "disk";
    if (r->backing >= rom_fm && r->backing < rom_fm + 0x4000u) return "fm";
    return "rom";
}
static void probe_cells(void) {
    if (msx.running || !bus_enabled()) return;
    uint8_t a8 = bus_io_read(0xA8), sec_orig[4] = { 0, 0, 0, 0 };
    memset(scan_kind, 0, sizeof scan_kind);
    for (int p = 0; p < 4; p++) {
        bus_io_write(0xA8, (uint8_t)((a8 & 0x3F) | (p << 6)));                  // page 3 -> primary p
        uint8_t orig = bus_mem_read(0xFFFF);                                     // ~sec when expanded
        bus_mem_write(0xFFFF, 0xA5); bus_drain();
        bool exp = bus_mem_read(0xFFFF) == (uint8_t)~0xA5;
        scan_exp[p] = exp; sec_orig[p] = (uint8_t)~orig;
        if (exp) { bus_mem_write(0xFFFF, sec_orig[p]); bus_drain(); }
        for (int s = 0; s < (exp ? 4 : 1); s++) {
            for (int pg = 0; pg < 4; pg++) {
                bus_io_write(0xA8, (uint8_t)((p << (pg * 2)) | (p << 6)));       // page pg and page 3 -> p
                if (exp) bus_mem_write(0xFFFF, (uint8_t)((s << (pg * 2)) | (s << 6)));
                bus_drain();
                uint16_t base = (uint16_t)(pg << 14); uint8_t *b = scan_head[p][s][pg]; bool all_ff = true, all_00 = true;
                for (int i = 0; i < 32; i++) { b[i] = bus_mem_read((uint16_t)(base + i)); if (b[i] != 0xFF) all_ff = false; if (b[i] != 0x00) all_00 = false; }
                static const uint16_t probe[] = { 0x0800, 0x1000, 0x2000, 0x3000, 0x3F00, 0x3FF0 };
                for (unsigned k = 0; k < sizeof probe / sizeof probe[0]; k++) { uint8_t v = bus_mem_read((uint16_t)(base + probe[k])); if (v != 0xFF) all_ff = false; if (v != 0x00) all_00 = false; }
                bool ram = false;
                if (pg == 0 || pg == 3) {                                          // write test away from FFFF and from any register window
                    uint16_t t = (uint16_t)(base + 0x3FF0); uint8_t v0 = bus_mem_read(t);
                    bus_mem_write(t, (uint8_t)~v0); bus_drain(); uint8_t v1 = bus_mem_read(t);
                    bus_mem_write(t, v0); bus_drain(); uint8_t v2 = bus_mem_read(t);
                    ram = v1 == (uint8_t)~v0 && v2 == v0;
                }
                if (bus_faulted()) goto restore;
                scan_kind[p][s][pg] = ram ? SK_RAM : all_ff ? SK_EMPTY : all_00 ? SK_ZERO : (b[0] == 'A' && b[1] == 'B') ? SK_ROM : SK_DATA;
            }
            if (exp) bus_mem_write(0xFFFF, 0);
        }
    }
    scanned = true;
    {   // MSX-MUSIC on the machine itself (built in: "APRLOPLL" at 4018h, FM-PAC: "PAC2OPLL"): the YM2413 is there too, auto mode leaves the ports to it
        bool has = false;
        for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) if (!memcmp(scan_head[p][s][1] + 0x1C, "OPLL", 4)) has = true;
        fm_configure(settings.fm, has);
    }
restore:
    for (int p = 0; p < 4; p++) { if (!scan_exp[p]) continue; bus_io_write(0xA8, (uint8_t)((a8 & 0x3F) | (p << 6))); bus_mem_write(0xFFFF, sec_orig[p]); }
    bus_io_write(0xA8, a8); bus_drain();
}
// What the Web UI calls the cell: the model's name, else what the scan saw. "je" = the MSX-JE ROM of
// the HB-F1XDJ (slot 0-3), the one built-in ROM the model does not cache: "SONY  JFEP  TINY DUMMY" at
// 4010h of page 1 and "SONY JFEP2" at the start of page 2, so look for "JFE" anywhere in the 32-byte heads.
static const char *cell_kind(int p, int s, int pg) {
    const char *m = model_name(p, s, pg); if (*m) return m;
    uint8_t k = scan_kind[p][s][pg];
    if (k == SK_ROM || k == SK_DATA) {
        for (int q = 0; q < 4; q++) for (unsigned i = 0; i + 3 <= sizeof scan_head[p][s][q]; i++) if (!memcmp(scan_head[p][s][q] + i, "JFE", 3)) return "je";
        return k == SK_ROM ? "rom" : "data";
    }
    return k == SK_RAM ? "ram" : k == SK_EMPTY ? "empty" : k == SK_ZERO ? "zeros" : "unknown";
}
// Can a virtual cartridge take pages `mask` of cell (p, s)? The model must have nothing there and the
// scan must have seen an empty bus (a real cartridge in slot 1 / 2 keeps its slot).
bool msx_cell_free(int p, int s, uint8_t mask, bool ignore_live, char *err, size_t n) {
    if (p < 0 || p > 3 || s < 0 || s > 3 || (!msx_slot_expanded(p) && s != 0)) { snprintf(err, n, "no such slot cell"); return false; }
    for (int pg = 0; pg < 4; pg++) {
        if (!((mask >> pg) & 1)) continue;
        if (s != 0 && msx_slot_virt_expanded(p)) continue;   // a virtual cell behind the connector (empty by construction, live or at the next start)
        // turboR: the BIOS calls the title ROM at 0-3:7900h on a cold boot (openMSX FS-A1ST/GT: "MSX Opening ROM",
        // 16 KB at 4000h). That cell is the hidden MSX-JE here: let a ROM be mounted on its page 1 anyway (2026-11-10).
        bool tr_open = settings.machine == 1 && p == 0 && s == 3 && pg == 1;
        if (model[p][s][pg].kind == K_FF) tr_open = true;   // a built-in ROM the turboR mode hides (Sony MSX-JE, FM-BASIC): free for a cartridge
        // turboR firmware set: its slot 3-3 MegaROM goes over the hidden FM-BASIC cell (the machine has a ROM there)
        if (settings.machine == 1 && settings.rom_ovr[3] && p == 3 && s == 3 && (pg == 1 || pg == 2)) tr_open = true;
        if (!tr_open && model[p][s][pg].kind != K_BUS) { snprintf(err, n, "page %d of %d-%d is %s", pg, p, s, model_name(p, s, pg)); return false; }
        if (!ignore_live && region[p][s][pg].kind == K_CART) { snprintf(err, n, "page %d of %d-%d has a cartridge", pg, p, s); return false; }
        if (!tr_open && scanned && scan_kind[p][s][pg] != SK_EMPTY && scan_kind[p][s][pg] != SK_NONE) { snprintf(err, n, "page %d of %d-%d is not empty on the machine", pg, p, s); return false; }
    }
    return true;
}
// Internal floppy drives: put the disk ROM cell into page 1 (its FDC registers live at 7FF8h-7FFFh
// there) and let fdc.c count them. reset_slot_hardware() follows in msx_start().
static void probe_drives(void) {
    if (msx.running || !bus_enabled()) return;
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) {
        if (model[p][s][1].kind != K_ROM || model[p][s][1].backing != rom_disk) continue;
        bus_io_write(0xA8, (uint8_t)((p << 2) | (p << 6)));                     // page 1 and page 3 -> p
        if (exp_bus(p)) bus_mem_write(0xFFFF, (uint8_t)((s << 2) | (s << 6)));
        bus_drain();
        fdc_probe_physical();
        if (exp_bus(p)) bus_mem_write(0xFFFF, 0);
        bus_io_write(0xA8, 0); bus_drain();
        return;
    }
}
void msx_slot_scan(void) {   // console: re-probe and print the table
    if (msx.running || !bus_enabled()) { printf("err stop first\n"); return; }
    probe_cells();
    for (int p = 0; p < 4; p++) {
        printf("slot %d: %s (model %s)%s\n", p, scan_exp[p] ? "expanded" : "not expanded", expanded[p] ? "expanded" : "not expanded", (bool)scan_exp[p] == (bool)expanded[p] ? "" : "  <-- differs");
        for (int s = 0; s < (scan_exp[p] ? 4 : 1); s++) for (int pg = 0; pg < 4; pg++) {
            const uint8_t *b = scan_head[p][s][pg]; uint8_t k = scan_kind[p][s][pg];
            printf("  %d-%d page %d: ", p, s, pg);
            if (k == SK_RAM) printf("RAM"); else if (k == SK_EMPTY) printf("empty (FF)"); else if (k == SK_ZERO) printf("zeros");
            else if (k == SK_ROM) printf("ROM \"AB\" init=%02x%02x stmt=%02x%02x dev=%02x%02x text=%02x%02x", b[3], b[2], b[5], b[4], b[7], b[6], b[9], b[8]);
            else printf("data %02x %02x %02x %02x %02x %02x %02x %02x ..", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
            const char *m = model_name(p, s, pg); if (*m) printf("   [model: %s]", m);
            printf("\n");
        }
    }
    printf("ok\n");
}
void msx_slotmap_json(void) {
    printf("{\"scanned\":%s,\"slots\":[", scanned ? "true" : "false");
    for (int p = 0; p < 4; p++) {
        bool exp = msx_slot_expanded(p), vexp = msx_slot_virt_expanded(p);
        printf("%s{\"p\":%d,\"exp\":%s,\"vexp\":%s,\"subs\":[", p ? "," : "", p, exp ? "true" : "false", vexp ? "true" : "false");
        for (int s = 0; s < (exp ? 4 : 1); s++) {
            printf("%s{\"s\":%d,\"pages\":[", s ? "," : "", s);
            for (int pg = 0; pg < 4; pg++) {
                int shelf; uint8_t type, pages; uint32_t off;
                bool unstarted = vexp && s != 0 && !virt_exp[p];   // expanded in the settings, not yet started: only a pending cartridge can be there
                // a running firmware window (turboR: 3-3 Panasonic MegaROM, 0-3 title ROM, 0-2 MSX-MUSIC ROM) is shown as what it is
                if (cart_internal_info(p, s, &shelf, &off, &type, &pages) && ((pages >> pg) & 1)) {
                    const char *role = type == IMG_PANASONIC ? "firmware" : off == FIRM_TITLE ? "title" : off == FIRM_MUSIC ? "music" : "rom";
                    printf("%s{\"k\":\"firm\",\"role\":\"%s\",\"shelf\":%d,\"pages\":%u}", pg ? "," : "", role, shelf, pages);
                } else if (cart_pending_info(p, s, &shelf, &type, &pages) && ((pages >> pg) & 1)) printf("%s{\"k\":\"cart\",\"shelf\":%d,\"type\":%u,\"pages\":%u}", pg ? "," : "", shelf, type, pages);
                else if (unstarted) printf("%s{\"k\":\"empty\"}", pg ? "," : "");
                else {
                    const char *k = cell_kind(p, s, pg); if (!strcmp(k, "hidden")) k = "empty";   // a hidden built-in ROM is a free cell
                    // a built-in ROM replaced by an override: say where the bytes come from (the firmware ROM or a single file)
                    int role = !strcmp(k, "bios") || !strcmp(k, "basic") ? OVR_MAIN : !strcmp(k, "sub") ? OVR_SUB : !strcmp(k, "kanji") ? OVR_KANJI : -1;
                    int ovr = role >= 0 && (rom_ovr_live & (1 << role)) ? ((rom_ovr_live & (1 << OVR_FIRM)) ? firm_idx() : (int)settings.rom_ovr[role] - 1) : -1;
                    if (ovr >= 0) printf("%s{\"k\":\"%s\",\"ovr\":%d}", pg ? "," : "", k, ovr);
                    else printf("%s{\"k\":\"%s\"}", pg ? "," : "", k);
                }
            }
            printf("]}");
        }
        printf("]}");
    }
    printf("]}\n");
}
static void sync_from_machine(void) {
    uint8_t a8 = bus_io_read(0xA8);
    msx.ppi_a8 = a8;
    if (msx.ram_segs == 4) { for (int i = 0; i < 4; i++) msx.mapper[i] = bus_io_read((uint16_t)(0xFC + i)) & 3; }
    else { msx.mapper[0] = 3; msx.mapper[1] = 2; msx.mapper[2] = 1; msx.mapper[3] = 0; }   // the real 2-bit registers cannot hold ours: power-on layout
    for (int p = 0; p < 4; p++) {
        if (!expanded[p]) { msx.sec[p] = 0; continue; }
        if (virt_exp[p]) continue;   // emulated register: keeps what reset_slot_hardware() / the program set
        bus_io_write(0xA8, (uint8_t)((a8 & 0x3F) | (p << 6)));
        msx.sec[p] = (uint8_t)~bus_mem_read(0xFFFF);
    }
    bus_io_write(0xA8, a8);
    bus_drain();
    remap();
}

// Z80 reset. The rest of the machine is not reset by us (we cannot drive /RESET), so the
// slot model is re-synchronised from the hardware instead of assumed.
void msx_reset_cpu(void) {
    bool was_running = msx.running;
    msx.running = false; bus_drain();
    z80_reset(&cpu); tr_reset();
    if (bus_enabled()) { reset_slot_hardware(); sync_from_machine(); }
    vdp_reset(); kbd_init();
    msx.resets++;
    msx.running = was_running;
}

// Mapper size from the settings; needs the PSRAM for anything above 64 KiB. Applied when the MSX (re)starts.
// turboR mode: the turboR BIOS never finishes its start with 64 KB (it restarts forever, 2026-12-15). Keep at least the
// RAM of the real machine: FS-A1GT 512 KB (the 4 MB firmware ROM), FS-A1ST 256 KB (the 2 MB one, or the four BIOS ROMs).
uint32_t msx_turbor_min_ram_kb(void) {
    if (settings.rom_ovr[3]) { const shelf_ent_t *e = shelf_get((int)settings.rom_ovr[3] - 1); if (e && e->size > 0x200000) return 512; }
    return 256;
}
bool msx_turbor_fix_ram(void) {   // true if settings.ram_kb was raised (the caller saves)
    if (settings.machine != 1) return false;
    uint32_t need = msx_turbor_min_ram_kb(), kb = settings.ram_kb;
    if (kb != 256 && kb != 512 && kb != 1024) kb = 64;
    if (kb >= need) return false;
    settings.ram_kb = need; return true;
}
static void apply_ram_size(void) {
    msx_turbor_fix_ram();   // a setting saved before this rule existed
    uint32_t kb = settings.ram_kb;
    if (kb != 256 && kb != 512 && kb != 1024) kb = 64;
    if (kb > 64 && !psram_info().ok) kb = 64;
    msx.ram_segs = (uint8_t)(kb / 16); msx.seg_mask = (uint8_t)(msx.ram_segs - 1);
    for (int i = 0; i < 4; i++) msx.mapper[i] &= msx.seg_mask;
}
// Address-line self-test (2026-11-08). Twice today A10 and A11 behaved as a wired OR on the machine side (U5 = 74HCT541
// channels 3/4, output pins 15/16) until the MSX was power-cycled: the Z80 fetched 0C16h's bytes at 0416h, stormed RST 38h
// and the screen stayed blank. With page 0 on the BIOS (slot 0-0) read 8 bytes at every single-bit address and, for pairs
// whose reads agree, at their union: three equal reads mean the two lines are ORed. A single-bit read equal to 0000h's
// bytes means that line never reaches the machine. Runs at every start; the result goes to jstatus (Web UI banner).
char msx_addr_fault[48];
static bool uniform8(const uint8_t *b) { for (int i = 1; i < 8; i++) if (b[i] != b[0]) return false; return true; }
void msx_addr_check(void) {
    msx_addr_fault[0] = 0;
    if (!bus_enabled() || msx.running) return;
    bus_io_write(0xA8, 0); if (expanded[0]) bus_mem_write(0xFFFF, 0); bus_drain();   // page 0 -> slot 0-0 (BIOS)
    uint8_t b0[8], single[14][8], u[8]; size_t n = 0;
    for (int k = 0; k < 8; k++) b0[k] = bus_mem_read((uint16_t)k);
    if (b0[0] != 0xF3 || b0[1] != 0xC3) { snprintf(msx_addr_fault, sizeof msx_addr_fault, "BIOS not at 0000 (%02X %02X)", b0[0], b0[1]); printf("addr check: %s\n", msx_addr_fault); return; }
    for (int i = 0; i < 14; i++) for (int k = 0; k < 8; k++) single[i][k] = bus_mem_read((uint16_t)((1u << i) + k));
    for (int i = 0; i < 14 && n < sizeof msx_addr_fault - 14; i++) if (!uniform8(single[i]) && !memcmp(single[i], b0, 8)) n += (size_t)snprintf(msx_addr_fault + n, sizeof msx_addr_fault - n, "%sA%d stuck", n ? " " : "", i);
    for (int i = 0; i < 14 && n < sizeof msx_addr_fault - 14; i++) for (int j = i + 1; j < 14 && n < sizeof msx_addr_fault - 14; j++) {
        if (uniform8(single[i]) || memcmp(single[i], single[j], 8)) continue;
        for (int k = 0; k < 8; k++) u[k] = bus_mem_read((uint16_t)((1u << i) + (1u << j) + k));
        if (!memcmp(u, single[i], 8)) n += (size_t)snprintf(msx_addr_fault + n, sizeof msx_addr_fault - n, "%sA%d/A%d OR", n ? " " : "", i, j);
    }
    bus_drain();
    if (msx_addr_fault[0]) printf("addr check: %s\n", msx_addr_fault);
}
// turboR firmware set: the slot 3-3 MegaROM (Panasonic mapper: Cockpit, MSX-JE, MSX-View), the title ROM at 0-3 (over a
// single TITLE.ROM the user may still have there: the firmware wins) and, if the cell is free, the MSX-MUSIC ROM at 0-2,
// all as windows of the one firmware entry (not saved: rebuilt here).
static void firm_carts_apply(void) {
    if (settings.machine != 1 || !(rom_ovr_live & (1 << OVR_FIRM))) return;
    int idx = firm_idx(); char err[80];
    if (!cart_set_window(3, 3, idx, IMG_PANASONIC, 0, 0, err, sizeof err)) printf("firm 3-3: %s\n", err);
    if (cart_present(0, 3)) cart_unload(0, 3);
    if (!cart_set_window(0, 3, idx, IMG_PLAIN, FIRM_TITLE, 0x4000, err, sizeof err)) printf("firm 0-3: %s\n", err);
    if (!cart_present(0, 2) && !cart_set_window(0, 2, idx, IMG_PLAIN, FIRM_MUSIC, 0x4000, err, sizeof err)) printf("firm 0-2: %s\n", err);
}
void msx_start(void) {
    if (msx.running) return;
    apply_ram_size();
    msx.machine = (uint8_t)(settings.machine == 1 ? 1 : 0);
    z80_r800 = msx.machine;
    describe_machine();          // machine-dependent model; drops the ROM cache (re-read below, ~0.2 s)
    rom_override_apply();
    tr_reset();
    fdc_init();
    bus_clear_fault();
    bus_enable(true);
    reset_slot_hardware();
    vdp_quiet();
    probe_cells();
    probe_drives();
    cart_unload_all();
    cart_restore();
    firm_carts_apply();
    // Both internal drives "none": hide the internal disk ROM from the BIOS (its page reads as an empty slot),
    // so it registers no drive and keeps no buffers - about 1.6 KB more for programs that need it (Nextor only).
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) for (int pg = 0; pg < 4; pg++)
        if (model[p][s][pg].kind == K_ROM && model[p][s][pg].backing == rom_disk) region[p][s][pg] = fdc_internal_hidden() ? (region_t){ K_FF, NULL, 0 } : model[p][s][pg];
    reset_slot_hardware();
    prefetch_roms();
    msx_addr_check();
    reset_slot_hardware();
    sync_from_machine();
    z80_reset(&cpu); vdp_reset(); kbd_init(); fm_reset();
    msx_iotrace_reset();
    tr_sw_sel = tr_sw_turbo = false;
    msx.running = true; msx.in_reset = false; msx.started = true; pace_armed = false;
}
void msx_resume(void) {
    if (msx.running || !msx.started || !bus_enabled() || bus_faulted()) { msx_start(); return; }
    msx.running = true; msx.in_reset = false; pace_armed = false;
}

void msx_stop(void) {
    if (!msx.running) return;
    msx.running = false;
    bus_drain();
}

uint8_t msx_phys_read(uint16_t a) { return bus_mem_read(a); }
void msx_phys_write(uint16_t a, uint8_t v) { bus_mem_write(a, v); bus_drain(); }

// Standard speed: hold the emulated T-state count to a 3.579545 MHz clock plus one wait state per M1
// cycle (the MSX inserts it), approximated as one T per instruction. Origin is re-armed whenever we fall
// more than PACE_SLIP_US behind (after a stop, a snapshot, a slow console command...).
#define PACE_SLIP_US 4000
#define TURBOR_HZ 19150000ull   // speed 2: turboR-like, 5.35x a 3.58 MHz Z80 (calibrated against WebMSX turboR on a BASIC loop, 2026-09-23)
// cpu.cycles / cpu.insns are 32-bit and wrap every few minutes at full speed: keep the origin 32-bit too
// and work with differences modulo 2^32 (a 64-bit origin made the wrap look like minutes of waiting -> hang).
static uint32_t pace_cyc0; static uint32_t pace_t0;
// turboR speed setting: the pace follows the S1990 CPU select (CHGCPU 0 = Z80 at 3.58 MHz, 1 = R800).
static inline bool fast_paced(void) { return msx.speed == 2 && !(msx.machine == 1 && (tr.cpu & 0x20)); }
static inline void pace(uint32_t now) {
    uint32_t t = cpu.cycles + cpu.insns;
    if (!pace_armed) { pace_armed = true; pace_cyc0 = t; pace_t0 = now; return; }
    uint32_t dt = t - pace_cyc0;                                          // T-states (+1 per M1) since the origin
    uint32_t target = (uint32_t)((uint64_t)dt * 1000000ull / (fast_paced() ? TURBOR_HZ : 3579545ull));   // us the emulated CPU would need
    uint32_t elapsed = now - pace_t0;
    if (elapsed > target + PACE_SLIP_US || target - elapsed > 100000) { pace_cyc0 = t; pace_t0 = now; return; }   // fell behind, or something is off: re-arm (never wait > 100 ms)
    while ((uint32_t)(time_us_32() - pace_t0) < target) tight_loop_contents();
    if (dt > 0x40000000u) { pace_cyc0 = t; pace_t0 = now; }              // re-base well before the modular difference could wrap
}
void msx_set_speed(uint8_t speed) { msx.speed = speed > 2 ? 1 : speed; pace_armed = false; }   // 0 MSX2 (3.58 MHz), 1 max, 2 turboR-like

// Run for a short burst, then look at the pins. Called from the console loop.
#define CHUNK_T 300
#define CHUNK_T_PACED 48   // standard speed: short bursts so the catch-up stalls stay well under the FDC's 32 us/byte
static volatile uint8_t stop_flag;
static uint32_t last_refresh_us; static uint8_t refresh_row;

void __not_in_flash_func(msx_service)(void) {
    if (!msx.running) return;
    uint64_t hi = gpio_get_all64() >> 32;
    bool reset_low = !((hi >> (PIN_RESET - 32)) & 1);
    if (reset_low) {
        if (!msx.in_reset) { msx.in_reset = true; bus_drain(); }
        return;                                   // hold while /RESET is asserted
    }
    if (msx.in_reset) { msx.in_reset = false; msx_reset_cpu(); }
    cpu.int_line = !((hi >> (PIN_INT - 32)) & 1);
    if (msx.machine == 1 && midi_irq()) cpu.int_line = 1;   // turboR mode: the GT's MIDI timer
    bool hold = false;
    if (logo_hold && logo_hold < 4) {   // turboR boot logo: see logo_loop_at
        if (logo_hold == 1) { logo_hold = 2; logo_seeks++; logo_c0 = cpu.cycles; }
        if (msx.speed != 1) logo_hold = 0;
        else if (logo_loop_at(cpu.pc)) { if (logo_hold == 2) { logo_hold = 3; pace_armed = false; } logo_c0 = cpu.cycles; hold = true; }
        else if (logo_hold == 2) { if ((uint32_t)(cpu.cycles - logo_c0) >= LOGO_SEEK_T) logo_hold = 0; }
        else if ((uint32_t)(cpu.cycles - logo_c0) >= LOGO_LEAVE_T) logo_hold = 4;
        else hold = true;
    }
    z80_run(&cpu, cpu.cycles + (msx.speed == 1 && !hold ? CHUNK_T : fast_paced() ? CHUNK_T_PACED * 5 : CHUNK_T_PACED), &stop_flag);
    msx.chunks++;
    if (z80_brk_hit) { z80_brk_hit = 0; msx.running = false; bus_drain(); printf("break: pc=%04x sp=%04x\n", cpu.pc, cpu.sp); return; }
    uint32_t now = time_us_32();
    if (msx.refresh_us && (uint32_t)(now - last_refresh_us) >= msx.refresh_us) { last_refresh_us = now; bus_refresh(refresh_row++); }
    if (bus_faulted()) { msx.faults++; msx.running = false; }
    if (msx.speed != 1 || hold) pace(now);
}

// ---- clock detect / autostart --------------------------------------------------------------
bool msx_clock_present(void) {
    // Sample CLK for 20 us: a 3.58 MHz clock toggles many times.
    int toggles = 0; bool last = gpio_get(PIN_CLK);
    absolute_time_t end = make_timeout_time_us(20);
    while (!time_reached(end)) { bool v = gpio_get(PIN_CLK); if (v != last) { toggles++; last = v; } }
    return toggles > 10;
}
uint32_t msx_clock_hz(void) {
    // Count rising edges of CLK for 200 us (polled at ~5 samples per 3.58 MHz period).
    uint32_t edges = 0; bool last = gpio_get(PIN_CLK);
    uint32_t t0 = time_us_32();
    while ((uint32_t)(time_us_32() - t0) < 200) { bool v = gpio_get(PIN_CLK); if (v && !last) edges++; last = v; }
    return edges < 20 ? 0 : edges * 5000;
}
#define BOOT_START_MAGIC 0x5A383053u   // watchdog scratch[0]: start the Z80 after this software reboot
void msx_request_start_after_reboot(void) { watchdog_hw->scratch[0] = BOOT_START_MAGIC; }
static bool autostart_done, reset_seen, power_on_boot, boot_start_requested;
// The RP2350 is powered by the MSX: a power-on/brown-out reset of the chip means the MSX was just switched on
// (a watchdog reboot after fwup/`reboot` is not). Sampling /RESET alone misses short reset pulses that end before
// the firmware is up.
void msx_autostart_init(void) {
    power_on_boot = (powman_hw->chip_reset & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS)) != 0;
    boot_start_requested = watchdog_hw->scratch[0] == BOOT_START_MAGIC;   // fwup / `reboot`: restart the MSX from the BIOS
    watchdog_hw->scratch[0] = 0;
}
static uint32_t autostart_ms, autostart_tries, faults_at_start;
#define AUTOSTART_TRIES   4          // first start + 3 retries
#define AUTOSTART_RETRY_MS 300       // gap before a retry
#define AUTOSTART_WINDOW_MS 5000     // only faults this soon after a start are retried
void msx_autostart_poll(void) {
    if (!gpio_get(PIN_RESET)) reset_seen = true;                  // MSX power-on: /RESET is held low for a while
    if (msx.running || (!settings.autostart && !boot_start_requested)) return;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (autostart_done) {
        // Retry after an early bus fault (seen once right after a cold boot): bounded, and only when the
        // stop came from a fault, not from a console `stop`.
        if (msx.faults == faults_at_start || autostart_tries >= AUTOSTART_TRIES) return;
        if (now - autostart_ms < AUTOSTART_RETRY_MS || now - autostart_ms > AUTOSTART_WINDOW_MS) return;
    } else if (!reset_seen && !power_on_boot && !boot_start_requested) return;             // bare RP reboot on a running MSX: RAM shadow is empty, do not start
    if (gpio_get(PIN_RESET) == 0) return;                         // still in reset
    if (!msx_clock_present()) return;
    autostart_done = true; autostart_tries++; autostart_ms = now;
    msx_start();
    faults_at_start = msx.faults;
    if (autostart_tries > 1) printf("autostart: retry %lu after bus fault\n", (unsigned long)autostart_tries - 1);
}
bool msx_power_on_boot(void) { return power_on_boot; }
uint32_t msx_uptime_s(void) { return to_ms_since_boot(get_absolute_time()) / 1000; }
