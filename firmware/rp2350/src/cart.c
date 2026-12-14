#include "cart.h"
#include "shelf.h"
#include "settings.h"
#include "psram.h"
#include "msx.h"
#include "scc.h"
#include "hardware/timer.h"
#include <string.h>
#include <stdio.h>

typedef struct { bool set, internal; int8_t p, s; int shelf; uint8_t type, basepage, pages; uint16_t nbanks8; uint32_t size, off, alloc; uint8_t *base, *sram; uint8_t bank[4]; bool scc_on, sccp_on; uint8_t scc_mode;
                 uint16_t pbank[8]; uint8_t pctl; uint8_t *regpage;   // Panasonic mapper
                 uint32_t sram_size; uint8_t sram_sel, sram_blk[4]; bool sram_dirty, sram_loaded; uint32_t sram_wr_us;   // ASCII + SRAM: bit n = region n (8 KB, 4000h + n * 2000h) shows the SRAM; dirty = written since the last copy to the card; loaded = the card's .srm (or nothing) was put in: 9-bit bank per 8 KB region (0000h..E000h), control byte 7FF9h, the 7F00h-7FFFh page with the readable registers   // Konami SCC: 9000h was last written with xx111111b (the chip compares the raw value, whatever the ROM size)
                 bool learn; uint8_t hits[9]; uint8_t nhits; uint8_t maxval; } cart_t;   // learn: watch the first mapper writes and fix a wrong guess (cart_observe)
static cart_t carts[CART_MAX];
// Konami Sound Cartridge (Snatcher / SD Snatcher): SCC-I plus 64 KB RAM seen as 8 KB segments 0-7 (Snatcher) or 8-15
// (SD Snatcher) through the Konami SCC bank registers. Mode register BFFEh/BFFFh: bits 0-2 = page 4000/6000/8000 in RAM
// mode (writes go to the RAM, the bank register of that page is unreachable), bit 4 = all four pages in RAM mode, bit 5 =
// SCC+ layout (B800h). The file behind the shelf entry is only a placeholder: the RAM starts zeroed. (msx.org wiki, 2026-11-08)
static inline bool is_scc_type(uint8_t t) { return t == IMG_KONAMI_SCC || t == IMG_SNATCHER || t == IMG_SDSNATCHER; }
static inline bool is_ram_type(uint8_t t) { return t == IMG_SNATCHER || t == IMG_SDSNATCHER; }
static inline bool is_sram_type(uint8_t t) { return t == IMG_ASCII8_SRAM || t == IMG_ASCII16_SRAM; }
static inline bool has_batt_sram(uint8_t t) { return is_sram_type(t) || t == IMG_PANASONIC; }   // kept on the card as <rom>.srm (csram)
#define ASCII_SRAM_SIZE(t) ((t) == IMG_ASCII8_SRAM ? 0x8000u : 0x2000u)   // ASCII 8K: 32 KB as the Koei cartridges (openMSX KOEI_32: bank value bits 0-1 pick the 8 KB block; the plain ASCII8-8 games with 8 KB only ever pick block 0) / ASCII 16K: 8 KB mirrored in the 16 KB page (openMSX ASCII16_8, A-Train; the 2 KB games address the first 2 KB)
static inline uint8_t ram_lo(uint8_t t) { return t == IMG_SDSNATCHER ? 8 : 0; }
#define SC_RAM_SIZE 0x10000u
static bool restart_needed;   // the pending configuration (settings.cart_cell) differs from what runs
bool cart_restart_needed(void) { return restart_needed; }
#define PEND_MAX 8                                        // settings.cart_cell[] + cart_cell2[]: the user cells that survive a restart (8 since 2.0.0)
#define CELL(i) (*settings_cart_cell(i))
#define CART_LO PSRAM_CART_LO                             // above the mapper RAM expansion
#define CART_HI PSRAM_CART_HI                             // below the virtual floppy images and the VRAM shadow
static cart_t *find(int p, int s) { for (int i = 0; i < CART_MAX; i++) if (carts[i].set && carts[i].p == p && carts[i].s == s) return &carts[i]; return NULL; }
int cart_index(int p, int s) { cart_t *c = find(p, s); return c ? (int)(c - carts) : -1; }
bool cart_parse_cell(const char *txt, int *p, int *s) {
    if (!txt || txt[0] < '0' || txt[0] > '3') return false;
    *p = txt[0] - '0'; *s = 0;
    if (txt[1] == 0) return true;
    if (txt[1] != '-' || txt[2] < '0' || txt[2] > '3' || txt[3] != 0) return false;
    *s = txt[2] - '0'; return true;
}

// ROMs known by their content: never guessed, never learned (type source "known").
//   Nextor kernel (ASCII 16K): "AB" header and its name in the first 1 KB. The static tally guesses it as Konami (10 : 9 : 8)
//   and the run-time learning then had to fix it; on 2026-11-12 that learning, next to the turboR firmware, stored ASCII 8K
//   instead and Nextor stopped booting.
//   VFONT.ROM (the vsuite repository's vfont, ASCII 16K): "VFONTROM" at offset 0, no "AB" header, nothing but font data (no mapper writes to tally).
static uint8_t rom_known_type(const uint8_t *rom, uint32_t size) {
    if (size >= 0x4000 && !memcmp(rom, "VFONTROM", 8)) return IMG_ASCII16;
    if (size < 0x400 || rom[0] != 'A' || rom[1] != 'B') return 0;
    for (uint32_t i = 0; i + 6 <= 0x400; i++) if (!memcmp(rom + i, "Nextor", 6)) return IMG_ASCII16;
    return 0;
}
int cart_guess_type(const uint8_t *rom, uint32_t size) {
    // Static guess: tally the targets of `LD (nnnn),A` (opcode 32h) that hit a mapper register window.
    // It works for most cartridges but not for those that compute the register address (Aleste writes
    // via HL): those are corrected at run time by cart_observe() from the writes actually made.
    if (size <= 0x8000) return IMG_PLAIN;
    if (rom_known_type(rom, size)) return rom_known_type(rom, size);
    int a8 = 0, a16 = 0, kon = 0, scc = 0;
    for (uint32_t i = 0; i + 2 < size; i++) {
        if (rom[i] != 0x32) continue;
        uint16_t ad = rom[i + 1] | (rom[i + 2] << 8);
        switch (ad) {
            case 0x4000: case 0x8000: case 0xA000: kon++; break;
            case 0x5000: case 0x9000: case 0xB000: scc++; break;
            case 0x6800: case 0x7800: a8++; break;
            case 0x6000: kon++; a8++; a16++; break;
            case 0x7000: scc++; a8++; a16++; break;
            case 0x77FF: a16++; break;
            default: break;
        }
    }
    if (a8) a8--;                                          // ASCII 8K shares most addresses: needs a clear lead
    int best = IMG_ASCII8, bv = a8;
    if (a16 >= bv) { best = IMG_ASCII16; bv = a16; }
    if (kon >= bv && kon) { best = IMG_KONAMI; bv = kon; }
    if (scc >= bv && scc) { best = IMG_KONAMI_SCC; bv = scc; }
    return best;
}

// ---- run-time check of the mapper type -------------------------------------------------------
// The bank-register windows of the four MegaROM mappers are almost disjoint:
//   ASCII 8K   6000 6800 7000 7800         ASCII 16K  6000 7000
//   Konami     6000 8000 A000 (4000-5FFF fixed)   Konami SCC  5000 7000 9000 B000
// While `learn` is set (type came from the static guess), every write into the cartridge pages is
// tallied per window; after a few writes the pattern names the mapper. A contradiction with the
// current type is corrected once: the type is changed, remembered in the cache catalog, and the MSX
// restarted (cart_learn_poll, from the console loop).
static void reset_banks(cart_t *c);
static void pana_regpage(cart_t *c);
static int learn_slot_pending;
static int window_of(uint16_t a) {                     // 0:5000 1:6000 2:6800 3:7000 4:7800 5:8000 6:9000 7:A000 8:B000, -1 other
    if (a >= 0x5000 && a < 0x5800) return 0;
    if (a >= 0x6000 && a < 0x8000) return 1 + ((a - 0x6000) >> 11);
    if (a >= 0x8000 && a < 0x8800) return 5;
    if (a >= 0x9000 && a < 0x9800) return 6;
    if (a >= 0xA000 && a < 0xA800) return 7;
    if (a >= 0xB000 && a < 0xB800) return 8;
    return -1;
}
static int learn_decide(const cart_t *c) {
    const uint8_t *h = c->hits;
    // Wait for a handful of writes and take a clear majority of the exclusive windows: Dragon Quest II
    // (ASCII 8K) writes 8000h / A000h (no-ops for its mapper) before its first 6800h / 7800h, and a
    // first-write verdict turned it into a Konami cartridge for good (stored in the catalog).
    if (c->nhits < 6) return IMG_AUTO;
    int scc = h[0] + h[6] + h[8], kon = h[5] + h[7], a8only = h[2] + h[4];
    int best = a8only, t = IMG_ASCII8;
    if (kon > best) { best = kon; t = IMG_KONAMI; }
    if (scc > best) { best = scc; t = IMG_KONAMI_SCC; }
    if (best >= 2 && best > scc + kon + a8only - best) return t;
    if (!scc && !kon && !a8only && (h[1] || h[3])) {   // only 6000/7000 seen: 16K unless a value exceeds the 16K bank count
        unsigned n16 = (c->nbanks8 + 1) / 2;
        return c->maxval >= n16 ? IMG_ASCII8 : IMG_ASCII16;
    }
    return IMG_AUTO;                                       // mixed or nothing yet: keep watching
}
void cart_observe(int p, int s, uint16_t a, uint8_t v) {
    cart_t *c = find(p, s); if (!c) return;
    if (!c->learn) return;
    int w = window_of(a);
    if (w < 0) return;
    if (c->hits[w] < 255) c->hits[w]++;
    // the highest value only counts if it could be a bank number for this ROM: the BIOS writes its RAM-search
    // patterns (FFh, AAh...) into 6000h-7FFFh of every slot at boot, and one such write turned a Nextor
    // ROM (ASCII 16K) into "ASCII 8K" for good on a fresh board (2026-11-07)
    if (v > c->maxval && v < c->nbanks8) c->maxval = v;
    if (c->nhits < 255) c->nhits++;
    int t = learn_decide(c);
    if (t == IMG_AUTO) return;
    if (t != c->type) { learn_slot_pending = (int)(c - carts) + 1; c->learn = false; }        // contradiction: fix it from the console loop
    else if (c->nhits >= 24) { c->learn = false; learn_slot_pending = (int)(c - carts) + 1; }   // confirmed: remember it in the catalog (console loop)
}
void cart_learn(int p, int s) { cart_t *c = find(p, s); if (c) { shelf_set_type_src(c->shelf, IMG_AUTO, TSRC_NONE); restart_needed = true; } }   // forget the stored type; the next start guesses again
void cart_learn_poll(void) {
    if (!learn_slot_pending) return;
    cart_t *c = &carts[learn_slot_pending - 1]; learn_slot_pending = 0; if (!c->set) return;
    int t = learn_decide(c); if (t == IMG_AUTO) return;
    if (t == c->type) { shelf_set_type_src(c->shelf, (uint8_t)t, TSRC_LEARN); return; }        // confirmed guess: stored so the next mount does not guess
    printf("cart %d-%d: mapper looks like %s (writes 5000:%u 6000:%u 6800:%u 7000:%u 7800:%u 8000:%u 9000:%u A000:%u B000:%u), was %s: restarting\n",
           c->p, c->s, img_type_name((uint8_t)t), c->hits[0], c->hits[1], c->hits[2], c->hits[3], c->hits[4], c->hits[5], c->hits[6], c->hits[7], c->hits[8], img_type_name(c->type));
    shelf_set_type_src(c->shelf, (uint8_t)t, TSRC_LEARN);              // remembered: the pending config says IMG_AUTO, so the next start uses it
    restart_needed = true;                              // the user restarts when convenient (the game is running with the wrong mapper)
}

static void reset_banks(cart_t *c) {
    // Konami mappers power up with the first 32 KB laid out contiguously. While the type is still a
    // guess the ASCII mappers start the same way: whatever the real mapper is, the ROM then boots as
    // it expects and its first register writes reveal the type (real ASCII cartridges start at 0s,
    // but their code always sets the banks before relying on them).
    c->scc_on = c->sccp_on = false; c->scc_mode = 0;
    memset(c->pbank, 0, sizeof c->pbank); c->pctl = 0; c->sram_sel = 0;   // Panasonic: every region at bank 0 (openMSX RomPanasonic::reset); ASCII+SRAM: ROM everywhere
    if (c->type == IMG_PANASONIC && c->base) pana_regpage(c);
    if (c->type == IMG_KONAMI || is_scc_type(c->type) || (c->learn && c->type == IMG_ASCII8)) { c->bank[0] = 0; c->bank[1] = 1; c->bank[2] = 2; c->bank[3] = 3; }
    else if (c->learn && c->type == IMG_ASCII16) { c->bank[0] = 0; c->bank[1] = 1; c->bank[2] = c->bank[3] = 0; }
    else memset(c->bank, 0, sizeof c->bank);
}
static bool alloc_psram(uint32_t size, uint8_t **base) {   // first fit between the carts already placed (64 KB aligned)
    uint32_t lo = CART_LO;
    for (;;) {
        bool moved = false;
        for (int i = 0; i < CART_MAX; i++) {
            const cart_t *o = &carts[i]; if (!o->set) continue;
            uint32_t ob = (uint32_t)o->base, oe = (ob + o->alloc + 0xFFFF) & ~0xFFFFu;
            if (lo < oe && lo + size > ob) { lo = oe; moved = true; }
        }
        if (!moved) break;
    }
    if (lo + size > CART_HI) return false;
    *base = (uint8_t *)lo; return true;
}
// Trailing all-FFh 8 KB blocks of a window are not loaded (a 4 MB turboR firmware dump holds ~2.5 MB; reads past the end give FFh).
static __attribute__((noinline)) uint32_t trim_ff(int idx, uint32_t off, uint32_t size) {
    static uint8_t t[512];
    while (size > 0x2000) {
        bool ff = true;
        for (uint32_t k = 0; k < 0x2000 && ff; k += sizeof t) { if (!shelf_read(idx, off + size - 0x2000 + k, t, sizeof t)) return size; for (unsigned i = 0; i < sizeof t; i++) if (t[i] != 0xFF) { ff = false; break; } }
        if (!ff) break;
        size -= 0x2000;
    }
    return size;
}
#define PANA_QUIET_US 5000000u   // see cart_sram_json
#define PANA_SRAM 0x8000u   // FS-A1GT: 32 KB (banks 80h-83h); an FS-A1ST has 16 KB, its firmware only uses 80h-81h
static bool set_nosave(int p, int s, int shelf_idx, uint8_t type, uint32_t off, uint32_t len, bool internal, char *err, size_t n) {
    const shelf_ent_t *e = shelf_get(shelf_idx);
    if (p < 0 || p > 3 || s < 0 || s > 3 || (!msx_slot_expanded(p) && s != 0)) { snprintf(err, n, "no such slot cell"); return false; }
    if (!e) { snprintf(err, n, "no such shelf entry"); return false; }
    if (e->type == IMG_DISK) { snprintf(err, n, "that is a disk image"); return false; }
    if (!psram_info().ok) { snprintf(err, n, "PSRAM not available"); return false; }
    cart_t *c = find(p, s);
    if (c) cart_eject(p, s);
    for (int i = 0; i < CART_MAX && !c; i++) if (!carts[i].set) c = &carts[i];
    if (!c) { snprintf(err, n, "no free cartridge slot (%d in use)", CART_MAX); return false; }
    memset(c, 0, sizeof *c);
    uint8_t t0 = type == IMG_AUTO ? e->type : type;
    if (is_ram_type(t0)) {                                     // Sound Cartridge: 64 KB of zeroed RAM, the file is a placeholder
        c->size = c->alloc = SC_RAM_SIZE;
        if (!alloc_psram(SC_RAM_SIZE, &c->base)) { snprintf(err, n, "no PSRAM room for the sound cartridge RAM"); return false; }
        memset(c->base, 0, SC_RAM_SIZE);
        c->p = (int8_t)p; c->s = (int8_t)s; c->shelf = shelf_idx; c->type = t0; c->nbanks8 = 16; c->basepage = 1; c->pages = 0x06;
        if (!msx_cell_free(p, s, c->pages, false, err, n)) return false;
        reset_banks(c); c->set = true; msx_set_cart_pages(p, s, c->pages); return true;
    }
    uint32_t size = len ? len : e->size - off;
    if (off >= e->size || off + size > e->size) { snprintf(err, n, "window %lu+%lu outside the %lu-byte entry", (unsigned long)off, (unsigned long)size, (unsigned long)e->size); return false; }
    // t0: the type as far as it is known before the bytes are in (the stored one, or the explicit one): the SRAM room and the
    // trim depend on it. A mount with type 0 (auto) and a stored ascii8-sram once got no SRAM at all (c->sram NULL, 2026-11-12).
    if (t0 == IMG_PANASONIC) { if (size > 0x200000) size = 0x200000; size = trim_ff(shelf_idx, off, size); }   // the FS-A1GT's banks 100h- hold the MSX-View ROM disk, reachable only through its DOS2 kernel (not run here): left out to save PSRAM (2026-11-12)
    c->alloc = t0 == IMG_PANASONIC ? ((size + 0x1FFF) & ~0x1FFFu) + PANA_SRAM + 0x100 : is_sram_type(t0) ? ((size + 0x1FFF) & ~0x1FFFu) + ASCII_SRAM_SIZE(t0) : size;   // + SRAM (+ the register read page)
    if (!alloc_psram(c->alloc, &c->base)) { snprintf(err, n, "no PSRAM room for %lu bytes", (unsigned long)c->alloc); return false; }
    if (!shelf_read(shelf_idx, off, c->base, size)) { snprintf(err, n, "cache read failed"); return false; }   // XIP copy or far flash
    if (t0 == IMG_PANASONIC) { c->sram = c->base + ((size + 0x1FFF) & ~0x1FFFu); memset(c->sram, 0, PANA_SRAM); c->regpage = c->sram + PANA_SRAM; c->sram_size = PANA_SRAM; c->sram_dirty = false; c->sram_loaded = false; }   // blank (the firmware sees that and initializes it) until the ESP puts the card's .srm in
    if (is_sram_type(t0)) { c->sram_size = ASCII_SRAM_SIZE(t0); c->sram = c->base + ((size + 0x1FFF) & ~0x1FFFu); memset(c->sram, 0xFF, c->sram_size); c->sram_sel = 0; memset(c->sram_blk, 0, sizeof c->sram_blk); c->sram_dirty = false; c->sram_loaded = false; }   // blank until the ESP puts the card's .srm in (sram put)   // volatile for now: the learning dictionary starts empty
    const uint8_t *src = c->base;
    bool guessed = type == IMG_AUTO && e->type == IMG_AUTO; uint8_t kt = rom_known_type(src, size); bool known = kt != 0;
    if (type == IMG_AUTO) type = e->type != IMG_AUTO ? e->type : (uint8_t)cart_guess_type(src, size);
    if (known && (type != kt || guessed)) { type = kt; shelf_set_type_src(shelf_idx, kt, TSRC_KNOWN); }   // known by content: a stored wrong verdict (ASCII 8K from a mislearn) is corrected, not obeyed
    c->learn = guessed && !known && type != IMG_PLAIN; memset(c->hits, 0, sizeof c->hits); c->nhits = 0; c->maxval = 0;
    c->p = (int8_t)p; c->s = (int8_t)s; c->shelf = shelf_idx; c->type = type; c->size = size; c->off = off; c->internal = internal;
    c->nbanks8 = (uint16_t)((size + 0x1FFF) / 0x2000);
    if (type == IMG_PLAIN) {
        uint32_t init = (src[0] == 'A' && src[1] == 'B') ? (src[2] | (src[3] << 8)) : 0;
        c->basepage = size > 0x8000 ? 0 : (init >= 0x8000 && size <= 0x4000) ? 2 : 1;
        if (size <= 0x8000 && size > 0x4000 && src[0x4000] == 'A' && src[0x4001] == 'B' && !(src[0] == 'A' && src[1] == 'B')) c->basepage = 0;   // header in the 2nd 16K: ROM starts at 0000
        int np = (int)((size + 0x3FFF) / 0x4000); c->pages = 0;
        for (int i = 0; i < np && c->basepage + i < 4; i++) c->pages |= 1 << (c->basepage + i);
    } else { c->basepage = 1; c->pages = 0x06; }
    if (!msx_cell_free(p, s, c->pages, false, err, n)) return false;
    reset_banks(c);
    c->set = true;
    msx_set_cart_pages(p, s, c->pages);
    return true;
}
// Pages a ROM will occupy, from its header (cheap: two short reads from the cache), for checks before it is loaded.
static uint8_t pages_for(const shelf_ent_t *e, int idx, uint8_t type) {
    if (type == IMG_AUTO) type = e->type;
    if (type != IMG_PLAIN && (type != IMG_AUTO || e->size > 0x8000)) return 0x06;   // MegaROM (or an unknown big ROM): 4000h-BFFFh
    uint8_t h[4] = { 0, 0, 0, 0 }, h2[2] = { 0, 0 }; shelf_read(idx, 0, h, 4); if (e->size > 0x4000) shelf_read(idx, 0x4000, h2, 2);
    uint32_t init = (h[0] == 'A' && h[1] == 'B') ? (h[2] | (h[3] << 8)) : 0;
    int basepage = e->size > 0x8000 ? 0 : (init >= 0x8000 && e->size <= 0x4000) ? 2 : 1;
    if (e->size <= 0x8000 && h2[0] == 'A' && h2[1] == 'B' && !(h[0] == 'A' && h[1] == 'B')) basepage = 0;
    int np = (int)((e->size + 0x3FFF) / 0x4000); uint8_t pages = 0;
    for (int i = 0; i < np && basepage + i < 4; i++) pages |= 1 << (basepage + i);
    return pages;
}
uint8_t cart_pages_of(int shelf_idx) { const shelf_ent_t *e = shelf_get(shelf_idx); return e && e->type != IMG_DISK && e->type != IMG_HDD ? pages_for(e, shelf_idx, e->type) : 0; }
static int pend_index(int p, int s) { for (int i = 0; i < PEND_MAX; i++) { uint32_t v = CELL(i); if (v && (int)((v >> 16) & 3) == p && (int)((v >> 20) & 3) == s) return i; } return -1; }
static void pend_save(void) {
    settings.cart_sel[0] = settings.cart_sel[1] = 0;
    for (int i = 0; i < PEND_MAX; i++) { uint32_t v = CELL(i); if (v && ((v >> 20) & 3) == 0 && (((v >> 16) & 3) == 1 || ((v >> 16) & 3) == 2)) settings.cart_sel[((v >> 16) & 3) - 1] = v & 0xFFFF; }
    settings_save();
}
// The configuration is written to the settings only; it is applied by the next MSX start (cart_restore),
// so a ROM that is running keeps running until the user restarts.
bool cart_set(int p, int s, int shelf_idx, uint8_t type, char *err, size_t n) {
    const shelf_ent_t *e = shelf_get(shelf_idx);
    if (p < 0 || p > 3 || s < 0 || s > 3 || (!msx_slot_expanded(p) && s != 0)) { snprintf(err, n, "no such slot cell"); return false; }
    if (!e) { snprintf(err, n, "no such shelf entry"); return false; }
    if (e->type == IMG_DISK) { snprintf(err, n, "that is a disk image"); return false; }
    if (!msx_cell_free(p, s, pages_for(e, shelf_idx, type), true, err, n)) return false;
    for (int k = 0; k < PEND_MAX; k++) { uint32_t v = CELL(k); if (v && (int)(v & 0xFF) - 1 == shelf_idx && !((int)((v >> 16) & 3) == p && (int)((v >> 20) & 3) == s)) { snprintf(err, n, "already in slot %d-%d", (int)((v >> 16) & 3), (int)((v >> 20) & 3)); return false; } }
    int i = pend_index(p, s);
    if (i < 0) for (int k = 0; k < PEND_MAX && i < 0; k++) if (!CELL(k)) i = k;
    if (i < 0) { snprintf(err, n, "no free cartridge slot (%d in use)", PEND_MAX); return false; }
    CELL(i) = (uint32_t)(shelf_idx + 1) | ((uint32_t)type << 8) | ((uint32_t)p << 16) | ((uint32_t)s << 20);
    pend_save(); shelf_touch(shelf_idx);
    const cart_t *live = find(p, s); if (!live || live->shelf != shelf_idx) restart_needed = true;   // already running that ROM: nothing to apply
    return true;
}
void cart_eject(int p, int s) {
    int i = pend_index(p, s); if (i < 0) return;
    CELL(i) = 0; pend_save(); if (find(p, s)) restart_needed = true;   // only a running ROM needs the restart to go away
}
void cart_unload(int p, int s) {
    cart_t *c = find(p, s); if (!c) return;
    memset(c, 0, sizeof *c); msx_set_cart_pages(p, s, 0);
}
void cart_unload_all(void) {   // MSX start: drop what runs, then cart_restore() loads the pending configuration
    scc_reset();
    for (int i = 0; i < CART_MAX; i++) if (carts[i].set) { int p = carts[i].p, s = carts[i].s; memset(&carts[i], 0, sizeof carts[i]); msx_set_cart_pages(p, s, 0); }
    restart_needed = false;
}
bool cart_pending_info(int p, int s, int *shelf, uint8_t *type, uint8_t *pages) {
    int i = pend_index(p, s); if (i < 0) return false;
    uint32_t v = CELL(i); int idx = (int)(v & 0xFF) - 1; const shelf_ent_t *e = shelf_get(idx); if (!e) return false;
    if (shelf) *shelf = idx; if (type) *type = (uint8_t)(v >> 8); if (pages) *pages = pages_for(e, idx, (uint8_t)(v >> 8)); return true;
}
bool cart_present(int p, int s) { return find(p, s) != NULL; }
bool cart_pending_uses_shelf(int shelf_idx) { for (int i = 0; i < PEND_MAX; i++) { uint32_t v = CELL(i); if (v && (int)(v & 0xFF) - 1 == shelf_idx) return true; } return false; }
bool cart_any_uses_shelf(int shelf_idx, int *p, int *s) {
    for (int i = 0; i < CART_MAX; i++) if (carts[i].set && carts[i].shelf == shelf_idx) { if (p) *p = carts[i].p; if (s) *s = carts[i].s; return true; }
    return false;
}
void cart_shelf_deleted(int i) {                  // catalog entry i removed: indices above it shift down (an inserted ROM is never deleted)
    bool ch = false;
    for (int k = 0; k < CART_MAX; k++) if (carts[k].set && carts[k].shelf > i) { carts[k].shelf--; ch = true; }
    for (int k = 0; k < PEND_MAX; k++) { uint32_t v = CELL(k); if (v && (int)(v & 0xFF) - 1 > i) { CELL(k) = v - 1; ch = true; } else if (v && (int)(v & 0xFF) - 1 == i) { CELL(k) = 0; ch = true; } }
    if (ch) pend_save();
}
void cart_restore(void) {
    char err[64]; bool any = false;
    for (int i = 0; i < PEND_MAX; i++) if (CELL(i)) any = true;
    for (int i = 0; i < PEND_MAX; i++) {
        uint32_t v = any ? CELL(i) : (i < 2 ? settings.cart_sel[i] : 0);    // pre-0.4.1 settings: slot 1 / 2 only
        if (!v) continue;
        int p = any ? (int)((v >> 16) & 3) : i + 1, s = any ? (int)((v >> 20) & 3) : 0;
        if (cart_present(p, s)) continue;
        if (!set_nosave(p, s, (int)(v & 0xFF) - 1, (uint8_t)(v >> 8), 0, 0, false, err, sizeof err)) printf("cart %d-%d: %s\n", p, s, err);
    }
}
// ---- battery SRAM of ASCII+SRAM cartridges and of the turboR firmware (Panasonic mapper, 32 KB: MSX-JE learning and user dictionary): copied from / to the card's <rom>.srm by the ESP (console `sram`) ----
void cart_sram_json(void) {   // [{"i":cart index,"cell":"1","shelf":N,"size":8192,"dirty":0|1,"loaded":0|1}]
    printf("["); bool first = true;
    for (int i = 0; i < CART_MAX; i++) {
        const cart_t *c = &carts[i]; if (!c->set || !has_batt_sram(c->type)) continue;
        // the turboR firmware's SRAM holds MSX-JE's work area too (written at every key in the Kanji input mode): offered to the card only once it has been quiet for PANA_QUIET_US
        bool dirty = c->sram_dirty && (c->type != IMG_PANASONIC || (uint32_t)(time_us_32() - c->sram_wr_us) >= PANA_QUIET_US);
        char cell[8]; if (msx_slot_expanded(c->p)) snprintf(cell, sizeof cell, "%d-%d", c->p, c->s); else snprintf(cell, sizeof cell, "%d", c->p);
        printf("%s{\"i\":%d,\"cell\":\"%s\",\"shelf\":%d,\"size\":%lu,\"dirty\":%d,\"loaded\":%d}", first ? "" : ",", i, cell, c->shelf, (unsigned long)c->sram_size, dirty ? 1 : 0, c->sram_loaded ? 1 : 0); first = false;
    }
    printf("]\n");
}
uint8_t *cart_sram_ptr(int i, uint32_t *size) { if (i < 0 || i >= CART_MAX || !carts[i].set || !has_batt_sram(carts[i].type)) return NULL; if (size) *size = carts[i].sram_size; return carts[i].sram; }
void cart_sram_mark(int i, bool loaded, bool dirty) { if (i < 0 || i >= CART_MAX || !carts[i].set) return; carts[i].sram_loaded = loaded; carts[i].sram_dirty = dirty; }
bool cart_set_window(int p, int s, int shelf_idx, uint8_t type, uint32_t off, uint32_t len, char *err, size_t n) {
    if (type == IMG_AUTO) { snprintf(err, n, "type needed"); return false; }
    if (cart_present(p, s)) { snprintf(err, n, "cell in use"); return false; }
    return set_nosave(p, s, shelf_idx, type, off, len, true, err, n);
}
bool cart_internal_info(int p, int s, int *shelf, uint32_t *off, uint8_t *type, uint8_t *pages) {
    const cart_t *c = find(p, s); if (!c || !c->internal) return false;
    if (shelf) *shelf = c->shelf; if (off) *off = c->off; if (type) *type = c->type; if (pages) *pages = c->pages; return true;
}
bool cart_info(int p, int s, int *shelf, uint8_t *type, uint8_t *pages) {
    const cart_t *c = find(p, s); if (!c) return false;
    if (shelf) *shelf = c->shelf; if (type) *type = c->type; if (pages) *pages = c->pages; return true;
}
static const cart_t *scc_cart(void) { for (int i = 0; i < CART_MAX; i++) if (carts[i].set && is_scc_type(carts[i].type)) return &carts[i]; return NULL; }
bool cart_scc_present(char *cell, size_t n) {
    const cart_t *c = scc_cart(); if (!c) return false;
    if (cell) { if (msx_slot_expanded(c->p)) snprintf(cell, n, "%d-%d", c->p, c->s); else snprintf(cell, n, "%d", c->p); }
    return true;
}

// Konami SCC: the sound registers sit at 9800h-9FFFh while bank register 3 (8000h-9FFFh) holds 3Fh.
// SCC: 9800h-9FFFh while 9000h holds xx111111b. SCC+ (SCC-I, Snatcher/SD Snatcher cartridge, what VGMPlay prefers): mode
// register BFFEh/BFFFh bit 5 selects the SCC+ layout at B800h-BFFFh, enabled while B000h was written with bit 7 set.
static inline bool scc_window(const cart_t *c, uint16_t a) { return is_scc_type(c->type) && !(c->scc_mode & 0x20) && (a & 0xF800) == 0x9800 && c->scc_on; }
static inline bool sccp_window(const cart_t *c, uint16_t a) { return is_scc_type(c->type) && (c->scc_mode & 0x20) && (a & 0xF800) == 0xB800 && c->sccp_on; }
// ---- Panasonic internal mapper (turboR firmware in slot 3-3; openMSX RomPanasonic, msx.org wiki "Panasonic mapper") ----
// 8 KB regions 0..7 for 0000h..E000h, bank register at 6000h + region * 400h (regions 5 and 6 swapped: 7400h = C000h,
// 7800h = A000h), 7FF8h = bit n -> 9th bit of region n, 7FF9h = control (bit 2: 7FF0h-7FF7h read the low bank bytes,
// bit 4: 7FF8h reads the 9th bits, bit 3: 7FF9h reads itself). Bank 80h-83h = SRAM (writable, in front of the ROM bytes there), 180h- = the main mapper
// RAM in 8 KB blocks, anything else = ROM. Only regions 2-5 (4000h-BFFFh) are ever seen here: the cartridge takes pages 1-2.
static __attribute__((noinline)) uint8_t *pana_ptr(const cart_t *c, uint16_t a) {
    unsigned b = c->pbank[a >> 13];
    if (b >= 0x180) return msx_ram_block8(b - 0x180) + (a & 0x1FFF);
    if (b >= 0x80 && b < 0x80 + PANA_SRAM / 0x2000) return c->sram + (b - 0x80) * 0x2000 + (a & 0x1FFF);
    // every other bank below 180h is ROM (openMSX RomPanasonic::changeBank). Banks 84h-FFh read FFh here until 2026-11-14:
    // the FS-A1GT has data in A0h-BFh and D0h-FFh (word processor segments, a copy of the ROM disk), the FS-A1ST word processor segments in A0h-BFh.
    // MSX-JE itself only uses banks 0Ch-0Eh (code), 40h-7Fh (dictionary, 512-byte sectors) and 80h-81h (SRAM: work area, learning, user dictionary)
    uint32_t off = (uint32_t)b * 0x2000 + (a & 0x1FFF);
    return off < c->size ? c->base + off : NULL;
}
static __attribute__((noinline)) void pana_regpage(cart_t *c) {   // the 7F00h-7FFFh page as the CPU sees it: the bank's bytes with the readable registers on top
    const uint8_t *src = pana_ptr(c, 0x7F00);
    if (src) memcpy(c->regpage, src, 256); else memset(c->regpage, 0xFF, 256);
    if (c->pctl & 0x04) for (int i = 0; i < 8; i++) c->regpage[0xF0 + i] = (uint8_t)c->pbank[i];
    if (c->pctl & 0x10) { uint8_t v = 0; for (int i = 0; i < 8; i++) if (c->pbank[i] & 0x100) v |= (uint8_t)(1 << i); c->regpage[0xF8] = v; }
    if (c->pctl & 0x08) c->regpage[0xF9] = c->pctl;
}
static __attribute__((noinline)) bool pana_write(cart_t *c, uint16_t a, uint8_t v) {   // true = the page tables must be rebuilt
    if (a >= 0x6000 && a < 0x7FF0) {
        unsigned r = (a & 0x1C00) >> 10; if (r == 5 || r == 6) r ^= 3;
        uint16_t nb = (uint16_t)((c->pbank[r] & 0x100) | v);
        if (c->pbank[r] == nb) return false;
        c->pbank[r] = nb; pana_regpage(c); return true;
    }
    if (a == 0x7FF8) {
        bool ch = false;
        for (int r = 0; r < 8; r++) { uint16_t nb = (uint16_t)((c->pbank[r] & 0xFF) | ((v >> r) & 1 ? 0x100 : 0)); if (nb != c->pbank[r]) { c->pbank[r] = nb; ch = true; } }
        if (ch) pana_regpage(c);
        return ch;
    }
    if (a == 0x7FF9) { c->pctl = v; pana_regpage(c); return true; }
    unsigned b = c->pbank[a >> 13];                         // data write: lands in SRAM / RAM banks only
    if (b >= 0x180 || (b >= 0x80 && b < 0x80 + PANA_SRAM / 0x2000)) { uint8_t *q = pana_ptr(c, a); if (q) *q = v; if (b < 0x180) { c->sram_dirty = true; c->sram_wr_us = time_us_32(); } if ((a & 0xFF00) == 0x7F00) pana_regpage(c); }
    return false;
}
const uint8_t *cart_read_ptr(int p, int s, uint16_t a) {
    const cart_t *c = find(p, s);
    if (!c) return NULL;
    if (c->type == IMG_PANASONIC) {
        if (a < 0x4000 || a >= 0xC000) return NULL;
        if ((c->pctl & 0x1C) && (a & 0xFF00) == 0x7F00) return c->regpage + (a & 0xFF);
        return pana_ptr(c, a);
    }
    if (c->type == IMG_RTYPE) {   // openMSX RomRType: 16 KB banks, 4000h-7FFFh fixed at bank 17h, 8000h-BFFFh selected by a write to 4000h-7FFFh
        if (a < 0x4000 || a >= 0xC000) return NULL;
        unsigned nb16 = (c->nbanks8 + 1) / 2, b = a < 0x8000 ? (nb16 > 0x17 ? 0x17 : nb16 - 1) : c->bank[1];
        uint32_t off = (uint32_t)b * 0x4000 + (a & 0x3FFF); return off < c->size ? c->base + off : NULL;
    }
    if (is_sram_type(c->type) && a >= 0x4000 && a < 0xC000) {
        unsigned r = (a - 0x4000) >> 13;   // 8 KB region 0-3 (ASCII 16K: both regions of a page carry the same flag)
        if (c->sram_sel & (1 << r)) return c->type == IMG_ASCII8_SRAM ? c->sram + (uint32_t)c->sram_blk[r] * 0x2000 + (a & 0x1FFF) : c->sram + (a & (c->sram_size - 1));
        uint32_t off = c->type == IMG_ASCII8_SRAM ? (uint32_t)(c->bank[r] & (c->nbanks8 - 1)) * 0x2000 + (a & 0x1FFF)
                                                  : (uint32_t)(c->bank[r >> 1] & ((c->nbanks8 + 1) / 2 - 1)) * 0x4000 + (a & 0x3FFF);
        return off < c->size ? c->base + off : NULL;
    }
    if (scc_window(c, a)) return scc_mem() + (a & 0xFF);
    if (sccp_window(c, a)) return scc_mem_plus() + (a & 0xFF);
    if (is_ram_type(c->type)) {
        if (a < 0x4000 || a >= 0xC000) return NULL;
        uint8_t seg = c->bank[(a - 0x4000) >> 13] & 0x0F, lo = ram_lo(c->type);
        return seg >= lo && seg < lo + 8 ? c->base + (uint32_t)(seg - lo) * 0x2000 + (a & 0x1FFF) : NULL;
    }
    switch (c->type) {
        case IMG_PLAIN: { uint32_t off = a - (uint32_t)c->basepage * 0x4000; return (a >> 14) >= c->basepage && off < c->size ? c->base + off : NULL; }
        case IMG_ASCII16: { if (a < 0x4000 || a >= 0xC000) return NULL; uint32_t off = (uint32_t)c->bank[(a - 0x4000) >> 14] * 0x4000 + (a & 0x3FFF); return off < c->size ? c->base + off : NULL; }
        default: { if (a < 0x4000 || a >= 0xC000) return NULL; uint32_t off = (uint32_t)c->bank[(a - 0x4000) >> 13] * 0x2000 + (a & 0x1FFF); return off < c->size ? c->base + off : NULL; }
    }
}
bool cart_write(int p, int s, uint16_t a, uint8_t v) {
    cart_t *c = find(p, s);
    if (!c) return false;
    if (c->type == IMG_PANASONIC) return a >= 0x4000 && a < 0xC000 ? pana_write(c, a, v) : false;
    if (is_ram_type(c->type)) {
        if ((a & 0xFFFE) == 0xBFFE) { c->scc_mode = v; scc_set_plus((v & 0x20) != 0); return true; }   // mode register: always reachable; remap for the SCC windows
        if (a < 0x4000 || a >= 0xC000) return false;
        uint8_t pg = (uint8_t)((a - 0x4000) >> 13);
        bool ram_w = (c->scc_mode & 0x10) || (pg < 3 && ((c->scc_mode >> pg) & 1));
        if (ram_w) { uint8_t seg = c->bank[pg] & 0x0F, lo = ram_lo(c->type); if (seg >= lo && seg < lo + 8) c->base[(uint32_t)(seg - lo) * 0x2000 + (a & 0x1FFF)] = v; return false; }
        if (scc_window(c, a)) { scc_write((uint8_t)a, v); return false; }
        if (sccp_window(c, a)) { scc_write_plus((uint8_t)a, v); return false; }
        if ((a & 0x1800) != 0x1000) return false;                   // bank registers 5000h / 7000h / 9000h / B000h
        if (pg == 2) c->scc_on = (v & 0x3F) == 0x3F;
        if (pg == 3) c->sccp_on = (v & 0x80) != 0 || (v & 0x3F) == 0x3F;
        c->bank[pg] = v & 0x0F; return true;
    }
    if (scc_window(c, a)) { scc_write((uint8_t)a, v); return false; }
    if (c->type == IMG_KONAMI_SCC && (a & 0xFFFE) == 0xBFFE) { c->scc_mode = v; scc_set_plus((v & 0x20) != 0); return true; }
    if (sccp_window(c, a)) { scc_write_plus((uint8_t)a, v); return false; }
    if (c->type == IMG_RTYPE) { if (a < 0x4000 || a >= 0x8000) return false; uint8_t nb = (uint8_t)((v & 0x10) ? v & 0x17 : v & 0x1F); if (c->bank[1] == nb) return false; c->bank[1] = nb; return true; }
    if (is_sram_type(c->type)) {   // ASCII 8K + 32 KB SRAM (openMSX RomAscii8_8 / KOEI_32 / WIZARDRY) / ASCII 16K + 8 KB SRAM (RomAscii16_2)
        if (a < 0x4000 || a >= 0xC000) return false;
        if (c->type == IMG_ASCII8_SRAM && a >= 0x6000 && a < 0x8000) {   // bank registers 6000h / 6800h / 7000h / 7800h, region = 4000h + i * 2000h
            unsigned i = (a - 0x6000) >> 11; uint8_t en = (uint8_t)(c->nbanks8 | 0x80);   // the SRAM selects with the bit just above the ROM bank bits, or bit 7 (Wizardry, openMSX WIZARDRY)
            uint8_t sel = c->sram_sel; if (v & en) { sel |= (uint8_t)(1 << i); c->sram_blk[i] = v & 3; } else sel &= (uint8_t)~(1 << i);
            bool ch = sel != c->sram_sel || c->bank[i] != v; c->sram_sel = sel; c->bank[i] = v; return ch;
        }
        if (c->type == IMG_ASCII16_SRAM && ((a >= 0x6000 && a < 0x6800) || (a >= 0x7000 && a < 0x7800))) {   // 6000h = 4000h-7FFFh, 7000h = 8000h-BFFFh; value 10h = the SRAM
            unsigned i = a >= 0x7000 ? 1 : 0; uint8_t bits = (uint8_t)(3 << (i * 2));
            uint8_t sel = c->sram_sel; if (v == 0x10) sel |= bits; else sel &= (uint8_t)~bits;
            bool ch = sel != c->sram_sel || c->bank[i] != v; c->sram_sel = sel; c->bank[i] = v; return ch;
        }
        unsigned r = (a - 0x4000) >> 13;
        if ((c->sram_sel & (1 << r)) && (r >= 2 || (r == 0 && c->type == IMG_ASCII8_SRAM))) {   // 8000h-BFFFh (both), 4000h-5FFFh too for the Koei kind; the ASCII 16K page 1 is read-only
            if (c->type == IMG_ASCII8_SRAM) c->sram[(uint32_t)c->sram_blk[r] * 0x2000 + (a & 0x1FFF)] = v; else c->sram[a & (c->sram_size - 1)] = v;
            c->sram_dirty = true;
        }
        return false;
    }
    int i = -1; uint8_t mask;
    switch (c->type) {
        case IMG_ASCII8:  if (a >= 0x6000 && a < 0x8000) i = (a - 0x6000) >> 11; mask = (uint8_t)(c->nbanks8 - 1); break;
        case IMG_ASCII16: if (a >= 0x6000 && a < 0x6800) i = 0; else if (a >= 0x7000 && a < 0x7800) i = 1; mask = (uint8_t)((c->nbanks8 + 1) / 2 - 1); break;
        case IMG_KONAMI:  if (a >= 0x6000 && a < 0xC000) i = (a - 0x4000) >> 13; mask = (uint8_t)(c->nbanks8 - 1); if (i == 0) i = -1; break;
        case IMG_KONAMI_SCC: if ((a & 0x1800) == 0x1000 && a >= 0x5000 && a < 0xC000) i = (a - 0x4000) >> 13; mask = (uint8_t)(c->nbanks8 - 1); break;
        default: return false;
    }
    if (i < 0 || i > 3) return false;
    // the SCC enable is the raw value written to 9000h, not the bank number: with the bank mask of a 128 KB ROM
    // (0Fh) 3Fh became 0Fh and the SCC never switched on (VGMPlay found no SCC, 2026-11-07)
    if (c->type == IMG_KONAMI_SCC && i == 2) c->scc_on = (v & 0x3F) == 0x3F;
    if (c->type == IMG_KONAMI_SCC && i == 3) c->sccp_on = (v & 0x80) != 0;
    uint8_t nb = v & mask;
    if (c->bank[i] == nb) return false;
    c->bank[i] = nb; return true;
}
void cart_print_json(void) {
    printf("{\"slots\":[");
    bool first = true;
    for (int i = 0; i < CART_MAX; i++) {
        const cart_t *c = &carts[i]; if (!c->set) continue;
        char cell[8]; if (msx_slot_expanded(c->p)) snprintf(cell, sizeof cell, "%d-%d", c->p, c->s); else snprintf(cell, sizeof cell, "%d", c->p);
        printf("%s{\"slot\":\"%s\",\"p\":%d,\"s\":%d,\"set\":true,\"pages\":%u", first ? "" : ",", cell, c->p, c->s, c->pages);
        first = false;
        if (c->type == IMG_PANASONIC) printf(",\"firm\":true,\"off\":%lu,\"pbank\":[%u,%u,%u,%u],\"pctl\":%u", (unsigned long)c->off, c->pbank[2], c->pbank[3], c->pbank[4], c->pbank[5], c->pctl);
        else if (c->internal) printf(",\"firm\":true,\"off\":%lu", (unsigned long)c->off);
        if (has_batt_sram(c->type)) printf(",\"sram\":%lu,\"sram_sel\":%u,\"sram_dirty\":%d,\"sram_loaded\":%d", (unsigned long)c->sram_size, c->sram_sel, c->sram_dirty ? 1 : 0, c->sram_loaded ? 1 : 0);
        printf(",\"shelf\":%d,\"type\":%u,\"tname\":\"%s\",\"size\":%lu,\"banks\":[%u,%u,%u,%u],\"learn\":%d,\"hits\":[%u,%u,%u,%u,%u,%u,%u,%u,%u]}", c->shelf, c->type, img_type_name(c->type), (unsigned long)c->size, c->bank[0], c->bank[1], c->bank[2], c->bank[3], c->learn ? 1 : 0, c->hits[0], c->hits[1], c->hits[2], c->hits[3], c->hits[4], c->hits[5], c->hits[6], c->hits[7], c->hits[8]);
    }
    // the configuration waiting for the next start (settings.cart_cell): what `cart set` queued, so a client can tell
    // "set, restart needed" from "not set" without a restart (the ESP's /api/turbor title ROM check, 2026-11-10)
    printf("],\"pending\":["); first = true;
    for (int p = 0; p < 4; p++) for (int s = 0; s < 4; s++) {
        int shelf; uint8_t type, pages; if (!cart_pending_info(p, s, &shelf, &type, &pages)) continue;
        char cell[8]; if (msx_slot_expanded(p)) snprintf(cell, sizeof cell, "%d-%d", p, s); else snprintf(cell, sizeof cell, "%d", p);
        printf("%s{\"slot\":\"%s\",\"shelf\":%d,\"type\":%u,\"pages\":%u}", first ? "" : ",", cell, shelf, type, pages); first = false;
        if (!msx_slot_expanded(p)) break;
    }
    printf("]}\n");
}
