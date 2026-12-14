#include "hdcache.h"
#include "flashfar.h"
#include "link.h"
#include "led.h"
#include "psram.h"
#include "shelf.h"
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include <string.h>
#include <stdio.h>

#define LINE_BYTES 0x10000u
#define LINES      ((FAR_END - FAR_BASE) / LINE_BYTES)   // 768
#define GRANULE    4096u
#define GRANULES   15u                                   // data granules per line; the 16th sector is the tag journal
#define LINE_DATA  (GRANULES * GRANULE)                  // 61440 bytes of image per line
#define TAG_OFF    LINE_DATA
#define TAG_REC    32u
#define TAG_SLOTS  (GRANULE / TAG_REC)                   // 128 records per erase of the tag sector
#define TAG_MAGIC  0x314c4448u                           // "HDL1"
#define ALL_DONE   ((uint16_t)((1u << GRANULES) - 1))
#define KEEP_MS    30000                                 // a granule taken by hdsync keeps its line from eviction this long (the ESP may re-mark it)

typedef struct __attribute__((packed)) { uint32_t magic, image_id, line_no, gen; uint16_t dirty; uint8_t present, rsv0; uint32_t erases, rsv1, crc; } tag_t;
_Static_assert(sizeof(tag_t) == TAG_REC, "tag record is 32 bytes");

enum { L_FREE = 0, L_PRESENT = 1, L_FILLING = 2 };
typedef struct { uint32_t image_id, line_no, gen, erases, taken_ms; uint16_t dirty, done; uint8_t state, slot; } hl_t;   // 28 bytes (padded); slot: next free tag record
_Static_assert(sizeof(hl_t) == 28, "table entry");
_Static_assert(LINES * sizeof(hl_t) <= 0x7000, "table fits the work area (PSRAM_WORK + 0x9000 .. + 0x10000)");
static hl_t *const tab = (hl_t *)PSRAM_WORK_HDC;
static uint8_t *const gbuf = (uint8_t *)PSRAM_WORK_HDC_BUF;   // granule staging (PSRAM: far_read/far_program stage it through SRAM themselves)
static uint8_t page[256] __attribute__((aligned(4)));         // SRAM: one tag page
static uint32_t gen_counter; static int last_hit = -1;
static hdcache_stats_t stats;
// background fill: one line at a time, one granule request in flight
static int fill_line = -1, fill_g = -1; static char fill_path[SHELF_PATH]; static uint32_t fill_size, fill_t0, fill_retry_ms; static int fill_errs; static bool fill_hold;   // fill_hold: finish the request in flight, start no new one

static uint32_t crc32b(const void *p, uint32_t n) { const uint8_t *b = p; uint32_t c = 0xFFFFFFFFu; while (n--) { c ^= *b++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1)); } return ~c; }
static inline uint32_t line_addr(int l) { return FAR_BASE + (uint32_t)l * LINE_BYTES; }
static inline bool in_psram(const void *p) { uintptr_t a = (uintptr_t)p; return a >= PSRAM_BASE && a < PSRAM_BASE + PSRAM_SIZE; }
static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

// ---- tag journal ----------------------------------------------------------------------------------
static bool tag_write(int l) {
    hl_t *e = &tab[l];
    if (e->slot >= TAG_SLOTS) { if (!far_erase_sector(line_addr(l) + TAG_OFF)) return false; e->slot = 0; stats.sector_erases++; }
    tag_t t = { .magic = TAG_MAGIC, .image_id = e->image_id, .line_no = e->line_no, .gen = e->gen, .dirty = e->dirty, .present = 1, .rsv0 = 0xFF, .erases = e->erases, .rsv1 = 0xFFFFFFFFu };
    t.crc = crc32b(&t, offsetof(tag_t, crc));
    memset(page, 0xFF, sizeof page); memcpy(page + (e->slot % 8) * TAG_REC, &t, TAG_REC);   // 0xFF bytes leave the other records alone
    if (!far_program(line_addr(l) + TAG_OFF + (e->slot / 8) * 256, page, 256)) return false;
    e->slot++; stats.tag_writes++;
    return true;
}
static void scan_line(int l) {   // the tag sector -> table entry (latest valid record wins)
    hl_t *e = &tab[l]; memset(e, 0, sizeof *e);
    int slot = TAG_SLOTS; bool have = false; tag_t best;
    for (uint32_t pg = 0; pg < GRANULE / sizeof page && slot == (int)TAG_SLOTS; pg++) {   // page by page, until the first erased record
        if (!far_read(line_addr(l) + TAG_OFF + pg * sizeof page, page, sizeof page)) return;
        for (uint32_t i = 0; i < sizeof page / TAG_REC; i++) {
            const tag_t *t = (const tag_t *)(page + i * TAG_REC);
            if (t->magic == 0xFFFFFFFFu) { slot = (int)(pg * (sizeof page / TAG_REC) + i); break; }   // erased from here on
            if (t->magic != TAG_MAGIC || t->crc != crc32b(t, offsetof(tag_t, crc))) {               // interrupted write: skip ...
                if (pg == 0 && i == 0) { slot = 0; break; }   // ... unless it is the first record: not a tag sector at all (old image data; 5.7 s boot scan otherwise, 2026-11-10). The line is FREE and gets erased before use.
                continue;
            }
            best = *t; have = true;
        }
    }
    e->slot = (uint8_t)slot;
    if (!have) return;
    e->image_id = best.image_id; e->line_no = best.line_no; e->gen = best.gen; e->erases = best.erases; e->dirty = best.dirty & ALL_DONE; e->done = ALL_DONE;
    e->state = best.present ? L_PRESENT : L_FREE;
    if (best.gen >= gen_counter) gen_counter = best.gen + 1;
}
void hdcache_init(void) {
    uint32_t t0 = now_ms(); gen_counter = 1;
    for (int l = 0; l < (int)LINES; l++) { scan_line(l); if ((l & 63) == 63) watchdog_update(); }
    stats.scan_ms = now_ms() - t0;
}

// ---- lookup / allocation ------------------------------------------------------------------------
static int lookup(uint32_t id, uint32_t line_no) {
    if (last_hit >= 0 && tab[last_hit].state && tab[last_hit].image_id == id && tab[last_hit].line_no == line_no) return last_hit;
    for (int l = 0; l < (int)LINES; l++) if (tab[l].state && tab[l].image_id == id && tab[l].line_no == line_no) { last_hit = l; return l; }
    return -1;
}
static int pick_victim(void) {
    int best = -1; uint32_t now = now_ms();
    for (int l = 0; l < (int)LINES; l++) {
        const hl_t *e = &tab[l];
        if (e->state == L_FREE) return l;
        if (e->state != L_PRESENT || e->dirty || l == fill_line) continue;
        if (e->taken_ms && now - e->taken_ms < KEEP_MS) continue;
        if (best < 0 || e->gen < tab[best].gen) best = l;
    }
    return best;
}
static int alloc_line(uint32_t id, uint32_t line_no) {   // erased and claimed, state FILLING (nothing done yet)
    int l = pick_victim(); if (l < 0) return -1;
    uint32_t erases = tab[l].erases + 1;
    led_note_disk();
    if (!far_erase(line_addr(l), LINE_BYTES)) { tab[l].state = L_FREE; return -1; }   // tag sector gone too: the line is FREE on the next boot until its tag is written
    stats.erases++;
    hl_t *e = &tab[l]; memset(e, 0, sizeof *e);
    e->image_id = id; e->line_no = line_no; e->gen = gen_counter++; e->erases = erases; e->state = L_FILLING; e->slot = 0;
    last_hit = l;
    return l;
}
static bool program_granule(int l, int g, const uint8_t *src_sram) {
    if (!far_program(line_addr(l) + (uint32_t)g * GRANULE, src_sram, GRANULE)) return false;
    tab[l].done |= (uint16_t)(1u << g);
    return true;
}
static bool read_granule_part(int l, uint32_t in, uint8_t *dst, uint32_t n) {   // in: offset inside the line's data
    if (!in_psram(dst)) return far_read(line_addr(l) + in, dst, n);
    if (!far_read(line_addr(l) + in, gbuf, n)) return false;
    memcpy(dst, gbuf, n); return true;
}

// ---- fetch from the card (through the ESP32) ------------------------------------------------------
static uint32_t granule_len(uint32_t size, uint32_t img_off) { return img_off >= size ? 0 : (size - img_off < GRANULE ? size - img_off : GRANULE); }
static bool fill_finish_request(void);
// One granule, blocking (<= 3 s). A pending background request is finished first so the replies stay in order.
static bool fetch_sync(const char *path, uint32_t size, uint32_t img_off, uint8_t *dst_sram) {
    if (fill_g >= 0 && !fill_finish_request()) { /* its result is lost; the fill retries */ }
    uint32_t want = granule_len(size, img_off);
    memset(dst_sram, 0, GRANULE);
    if (!want) return true;
    // Right after power-on the ESP32 is still booting (link, card) while Nextor already reads the boot sectors:
    // a miss then must wait for it, not fail (2026-11-10: the MSX fell into BASIC; with 25 s it still hit "Data error" once). Later, 3 s is enough.
    uint32_t t0 = now_ms(), budget = t0 < 120000 ? 60000 : 3000;   // a link outage + UART/SPI renegotiation took ~40 s in a test (02:33); the MSX just waits
    for (;;) {
        int got = link_fetch(path, img_off, want, dst_sram, 3000, NULL);
        if (got >= 0 && (uint32_t)got >= want) return true;
        if (now_ms() - t0 > budget) { stats.fetch_err++; return false; }
        stats.fetch_retry++;
        absolute_time_t w = make_timeout_time_ms(300); while (!time_reached(w)) { link_pump(); watchdog_update(); }
    }
}
// Background fill: issue the next request / take the reply and program it.
static bool fill_finish_request(void) {   // wait for the in-flight granule (used before a sync fetch); no new request meanwhile
    absolute_time_t end = make_timeout_time_ms(3500);
    fill_hold = true;
    while (fill_g >= 0 && !time_reached(end)) { hdcache_poll(); watchdog_update(); }
    fill_hold = false;
    return fill_g < 0;
}
static void fill_done(void) {
    hl_t *e = &tab[fill_line];
    if (tag_write(fill_line)) { e->state = L_PRESENT; stats.fills++; stats.fill_ms += now_ms() - fill_t0; }
    else e->state = L_FREE;   // could not record it: the line is lost (its dirty data too; the wb slot already flushed, nothing to do)
    fill_line = -1; fill_g = -1; fill_errs = 0;
}
// Binary transfers over the link (fwup, shelf put) read raw bytes from the rx ring: a card fetch in flight would land
// in them. hold: finish the request in flight and issue no new one until release.
static bool hold_all;
void hdcache_hold(void) { hold_all = true; if (fill_g >= 0) fill_finish_request(); }
void hdcache_release(void) { hold_all = false; }
void hdcache_poll(void) {
    if (fill_line < 0 || hold_all) return;
    hl_t *e = &tab[fill_line];
    if (fill_g < 0) {
        if (fill_hold) return;
        if (e->done == ALL_DONE) { fill_done(); return; }
        if (fill_retry_ms && now_ms() - fill_retry_ms < 1000) return;
        int g = 0; while (e->done & (1u << g)) g++;
        uint32_t img_off = e->line_no * LINE_DATA + (uint32_t)g * GRANULE, want = granule_len(fill_size, img_off);
        if (!want) { memset(gbuf, 0, GRANULE); if (program_granule(fill_line, g, gbuf)) return; fill_errs++; }     // beyond the end of the image: zeros
        else if (link_fetch_begin(fill_path, img_off, want, gbuf, 3000)) { fill_g = g; return; }
        fill_retry_ms = now_ms() | 1;
        if (++fill_errs > 20) { e->state = L_FREE; fill_line = -1; fill_g = -1; fill_errs = 0; }   // give up (dirty granules in it are lost: see the note in hdcache.h)
        return;
    }
    int r = link_fetch_poll(NULL);
    if (r == 0) return;
    if (r < 0) { stats.fetch_err++; fill_g = -1; fill_retry_ms = now_ms() | 1; if (++fill_errs > 20) { e->state = L_FREE; fill_line = -1; fill_errs = 0; } return; }
    uint32_t img_off = e->line_no * LINE_DATA + (uint32_t)fill_g * GRANULE, want = granule_len(fill_size, img_off);
    if ((uint32_t)r < want) memset(gbuf + r, 0, GRANULE - r);
    if (!program_granule(fill_line, fill_g, gbuf)) fill_errs++;
    fill_g = -1; fill_retry_ms = 0;
}
static void fill_start(int l, const char *path, uint32_t size) {
    fill_line = l; fill_g = -1; fill_errs = 0; fill_retry_ms = 0; fill_t0 = now_ms(); fill_size = size;
    strncpy(fill_path, path, sizeof fill_path - 1); fill_path[sizeof fill_path - 1] = 0;
}
static void fill_complete_sync(void) {   // finish the current fill now (a second line must be allocated)
    absolute_time_t end = make_timeout_time_ms(5000);
    while (fill_line >= 0 && !time_reached(end)) { hdcache_poll(); watchdog_update(); }
}

// ---- access -----------------------------------------------------------------------------------------
bool hdcache_read(uint32_t id, uint32_t size, const char *path, uint32_t off, uint8_t *dst, uint32_t n) {
    if (!n || n > GRANULE || (off % GRANULE) + n > GRANULE || off + n > size) return false;
    uint32_t line_no = off / LINE_DATA, in = off % LINE_DATA; int g = (int)(in / GRANULE);
    int l = lookup(id, line_no);
    if (l >= 0 && (tab[l].done & (1u << g))) { stats.hits++; return read_granule_part(l, in, dst, n); }
    stats.misses++;
    uint32_t g_off = line_no * LINE_DATA + (uint32_t)g * GRANULE;
    if (!fetch_sync(path, size, g_off, gbuf)) return false;
    memcpy(dst, gbuf + (in % GRANULE), n);
    if (l >= 0) { program_granule(l, g, gbuf); return true; }                    // the line being filled: this granule is now in
    if (fill_line >= 0) return true;                                             // another line is filling: served, not cached
    l = alloc_line(id, line_no);
    if (l < 0) return true;
    if (program_granule(l, g, gbuf)) fill_start(l, path, size); else tab[l].state = L_FREE;
    return true;
}
bool hdcache_write(uint32_t id, uint32_t size, const char *path, uint32_t off, const uint8_t *src) {
    if (off % GRANULE || off + GRANULE > size + GRANULE - 1) return false;
    uint32_t line_no = off / LINE_DATA, in = off % LINE_DATA; int g = (int)(in / GRANULE);
    memcpy(gbuf, src, GRANULE);
    int l = lookup(id, line_no);
    if (l < 0) {
        if (fill_line >= 0) fill_complete_sync();
        if (fill_line >= 0) return false;
        l = alloc_line(id, line_no); if (l < 0) return false;
        fill_start(l, path, size);
    } else if (tab[l].done & (1u << g)) {
        if (!far_erase_sector(line_addr(l) + (uint32_t)g * GRANULE)) return false;
        stats.sector_erases++;
    }
    led_note_disk();
    if (!program_granule(l, g, gbuf)) return false;
    tab[l].dirty |= (uint16_t)(1u << g); tab[l].taken_ms = 0; stats.writes++;
    if (tab[l].state == L_PRESENT) return tag_write(l);   // a line still filling records its dirty bits when the fill completes
    return true;
}
void hdcache_mark_dirty(uint32_t id, uint32_t block) {
    int l = lookup(id, block / GRANULES); if (l < 0) return;
    uint16_t bit = (uint16_t)(1u << (block % GRANULES));
    if (tab[l].dirty & bit) return;
    tab[l].dirty |= bit;
    if (tab[l].state == L_PRESENT) tag_write(l);
}
int hdcache_take_dirty(uint8_t *rec, int (*shelf_of)(uint32_t)) {
    static int rr;
    for (int k = 0; k < (int)LINES; k++) {
        int l = (rr + k) % (int)LINES; hl_t *e = &tab[l];
        if (e->state != L_PRESENT || !e->dirty) continue;
        int g = 0; while (!(e->dirty & (1u << g))) g++;
        int shelf = shelf_of(e->image_id);
        if (shelf < 0) { e->dirty = 0; tag_write(l); continue; }            // the image's entry is gone: nothing to copy back to
        if (!far_read(line_addr(l) + (uint32_t)g * GRANULE, rec + 8, GRANULE)) return 0;
        uint32_t block = e->line_no * GRANULES + (uint32_t)g;
        rec[0] = (uint8_t)shelf; rec[1] = rec[2] = rec[3] = 0; memcpy(rec + 4, &block, 4);
        e->dirty &= (uint16_t)~(1u << g); e->taken_ms = now_ms() | 1;
        tag_write(l);
        rr = l;
        return 1;
    }
    return 0;
}
bool hdcache_image_dirty(uint32_t id) { for (int l = 0; l < (int)LINES; l++) if (tab[l].state && tab[l].image_id == id && tab[l].dirty) return true; return false; }
bool hdcache_any_dirty(void) { for (int l = 0; l < (int)LINES; l++) if (tab[l].state && tab[l].dirty) return true; return false; }
void hdcache_drop_image(uint32_t id) { for (int l = 0; l < (int)LINES; l++) if (tab[l].state && tab[l].image_id == id) { if (l == fill_line) { fill_line = -1; fill_g = -1; } tab[l].dirty = 0; tab[l].state = L_FREE; } }
const hdcache_stats_t *hdcache_stats(void) {
    stats.present = stats.dirty_lines = stats.free_lines = 0;
    for (int l = 0; l < (int)LINES; l++) { if (tab[l].state == L_PRESENT) stats.present++; if (tab[l].state == L_FREE) stats.free_lines++; if (tab[l].state && tab[l].dirty) stats.dirty_lines++; }
    return &stats;
}
int hdcache_fill_line(void) { return fill_line; }
void hdcache_print(void) {
    const hdcache_stats_t *s = hdcache_stats();
    printf("hdc lines=%u present=%lu free=%lu dirty=%lu filling=%d(g=%d) hits=%lu misses=%lu fills=%lu (avg %lu ms) writes=%lu erases=%lu sector_erases=%lu tag_writes=%lu fetch_err=%lu fetch_retry=%lu scan=%lu ms gen=%lu\n",
           (unsigned)LINES, (unsigned long)s->present, (unsigned long)s->free_lines, (unsigned long)s->dirty_lines, fill_line, fill_g, (unsigned long)s->hits, (unsigned long)s->misses,
           (unsigned long)s->fills, (unsigned long)(s->fills ? s->fill_ms / s->fills : 0), (unsigned long)s->writes, (unsigned long)s->erases, (unsigned long)s->sector_erases,
           (unsigned long)s->tag_writes, (unsigned long)s->fetch_err, (unsigned long)s->fetch_retry, (unsigned long)s->scan_ms, (unsigned long)gen_counter);
}
