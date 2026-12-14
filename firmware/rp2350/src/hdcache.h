#pragma once
#include <stdint.h>
#include <stdbool.h>
// Line cache for virtual hard disk images in the far flash (16-64 MB). The card holds the image; the RP2350 keeps
// 64 KiB lines of it: 15 granules of 4 KiB of image data plus one 4 KiB sector of tag records (image id, line
// number, dirty bits, LRU generation, erase count, 32 bytes each, appended as a journal, 128 per erase). A line is
// filled on the first miss: the granule the MSX asked for is fetched from the card through the ESP32 (`?rd`, about
// 11 ms), programmed, and the other 14 follow in the background (hdcache_poll). Writes land in the line (one 4 KiB
// sector erase + program) and set the granule's dirty bit; the ESP32 copies dirty granules back to the card
// (hdsync records, 4 KiB block = line * 15 + granule). Nothing is imported up front and the image size is no
// longer limited by the flash. Started 2026-11-10; measurements in lab/notes/board-2.0.md.
typedef struct { uint32_t hits, misses, fills, fill_ms, writes, erases, sector_erases, fetch_err, fetch_retry, tag_writes, present, dirty_lines, free_lines, scan_ms; } hdcache_stats_t;
void hdcache_init(void);                                            // after psram_init: scans the tag sectors (table in PSRAM)
void hdcache_poll(void);
void hdcache_hold(void);                                            // before a binary transfer on the link (fwup, shelf put): no card fetch in flight
void hdcache_release(void);                                            // console loop: background fill
// off/n: n <= 4096 and inside one 4 KiB granule. dst/src may be in PSRAM (staged through SRAM here).
bool hdcache_read(uint32_t image_id, uint32_t image_size, const char *path, uint32_t off, uint8_t *dst, uint32_t n);
bool hdcache_write(uint32_t image_id, uint32_t image_size, const char *path, uint32_t off, const uint8_t *src);   // one 4 KiB granule, off 4 KiB aligned
void hdcache_mark_dirty(uint32_t image_id, uint32_t block);         // the card write failed on the ESP32: copy it back again later
int  hdcache_take_dirty(uint8_t *rec, int (*shelf_of)(uint32_t image_id));   // one hdsync record { u8 shelf, u8 pad[3], u32 block, u8 data[4096] }; 0 if none
bool hdcache_image_dirty(uint32_t image_id);
bool hdcache_any_dirty(void);
void hdcache_drop_image(uint32_t image_id);                         // forget every line of an image (its entry was deleted)
const hdcache_stats_t *hdcache_stats(void);
void hdcache_print(void);                                           // console `hdc`
int  hdcache_fill_line(void);                                       // -1 when idle (for `hdc`)
