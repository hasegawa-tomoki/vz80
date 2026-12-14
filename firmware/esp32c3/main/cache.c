#include "cache.h"
#include "files.h"
#include "link.h"
#include "sd.h"
#include "web.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
static const char *TAG = "cache";
#define MOUNT "/sdcard"

bool sd_path_ok(const char *p) { return p && p[0] == '/' && !strstr(p, "..") && strlen(p) < 200; }
const char *sd_path_err(const char *p) {
    if (!p || !p[0]) return "err no path\n";
    if (strlen(p) >= 200) return "err path too long (200 文字以上。フォルダを含めて 199 文字まで)\n";
    if (p[0] != '/' || strstr(p, "..")) return "err bad path\n";
    if (!sd_mounted()) return "err no card\n";
    return "err bad path\n";
}
#include "romdb.h"
#include "esp_rom_crc.h"
// MAME's MSX cartridge lists (CC0) as a CRC32 -> mapper type table (tools/romdb/mkromdb.py): a ROM found there needs no
// guessing and no run-time learning. 0 = not listed.
static int romdb_lookup(uint32_t crc) {
    int lo = 0, hi = ROMDB_N - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (romdb[m].crc == crc) return romdb[m].type; if (romdb[m].crc < crc) lo = m + 1; else hi = m - 1; }
    return 0;
}
int img_type_for(const char *path, long size) {
    const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
    if (!strcasecmp(b, "snatcher.rom")) return 6;                 // Konami Sound Cartridge placeholders: the name sets the type (cart.c ignores the content)
    if (!strcasecmp(b, "sdsnatcher.rom")) return 7;
    const char *e = strrchr(path, '.'); if (!e) return 0;
    if (!strcasecmp(e, ".hdd")) return 10;
    if (!strcasecmp(e, ".dsk") || !strcasecmp(e, ".dim") || !strcasecmp(e, ".img")) return size > 737280 ? 10 : 9;
    return 0;
}
static bool reply_ok(const char *cmd, char *out, size_t n, int ms) { return link_command(cmd, out, n, ms) > 0 && !strncmp(out, "ok", 2); }

// ---- catalog (JSON from the RP) ----------------------------------------------------------------
static char catalog[12288]; static bool have_catalog;
const char *cache_catalog_json(bool refresh) {
    if (refresh || !have_catalog) { if (link_command("shelf", catalog, sizeof catalog, 3000) > 0 && catalog[0] == '{') have_catalog = true; else { catalog[0] = 0; have_catalog = false; } }
    return catalog;
}
static const char *find_entry(int idx) {   // pointer to "{\"i\":idx," in the catalog
    char key[24]; snprintf(key, sizeof key, "{\"i\":%d,", idx);
    return strstr(catalog, key);
}
static uint32_t field_u(const char *obj, const char *name) { char k[24]; snprintf(k, sizeof k, "\"%s\":", name); const char *p = strstr(obj, k); return p ? strtoul(p + strlen(k), NULL, 10) : 0; }
static int entry_lines(int idx) { cache_catalog_json(false); const char *o = find_entry(idx); return o ? (int)field_u(o, "lines") : 0; }   // hard disk image cached by line on the RP (no whole copy exists)
void have_catalog_reset(void) { have_catalog = false; }
bool cache_entry(int idx, char *path, size_t pn, uint32_t *size, uint32_t *mtime, int *dirty) {
    cache_catalog_json(false);
    const char *o = find_entry(idx); if (!o) return false;
    const char *p = strstr(o, "\"path\":\""); if (!p) return false; p += 8;
    size_t i = 0; while (*p && *p != '"' && i < pn - 1) { if (*p == '\\') p++; path[i++] = *p++; } path[i] = 0;
    if (size) *size = field_u(o, "size");
    if (mtime) *mtime = field_u(o, "mtime");
    if (dirty) *dirty = (int)field_u(o, "dirty");
    return true;
}
int cache_lookup(const char *path, uint32_t *size, uint32_t *mtime, int *dirty) {
    cache_catalog_json(false);
    for (int i = 0; i < 64; i++) { char p[208]; if (!cache_entry(i, p, sizeof p, size, mtime, dirty)) continue; if (!strcmp(p, path)) return i; }
    return -1;
}
int cache_find(const char *path) { return cache_lookup(path, NULL, NULL, NULL); }

// ---- import / uncache ----------------------------------------------------------------------------
bool cache_import(const char *path, char *status, size_t n) {
    uint8_t *buf = iobuf; char full[256], cmd[320], st[200];   // httpd task only (cache_mount / cache_rom handlers)
    if (!sd_path_ok(path) || !sd_mounted()) { snprintf(status, n, "%s", sd_path_err(path)); return false; }
    snprintf(full, sizeof full, MOUNT "%s", path);
    struct stat sb; if (stat(full, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size <= 0) { snprintf(status, n, "err not a file"); return false; }
    FILE *f = fopen(full, "rb"); if (!f) { snprintf(status, n, "err cannot open"); return false; }
    snprintf(cmd, sizeof cmd, "shelf put %ld %d %lu %s", (long)sb.st_size, img_type_for(path, (long)sb.st_size), (unsigned long)sb.st_mtime, path);
    if (link_push_begin(cmd, st, sizeof st)) { fclose(f); snprintf(status, n, "%s", st); return false; }
    long got = 0; uint32_t crc = 0; bool rom = img_type_for(path, (long)sb.st_size) == 0 && sb.st_size <= 0x200000;   // a ROM of unknown type: look it up by CRC below
    while (got < sb.st_size) {
        size_t k = fread(buf, 1, 4096, f);
        if (!k || link_fwup_piece(buf, k, 8000)) { fclose(f); link_fwup_end(1000); snprintf(status, n, "%s", k ? st : "err read"); return false; }
        if (rom) crc = esp_rom_crc32_le(crc, buf, k);
        got += k;
        if ((got & 0xFFFFF) == 0) web_touch();   // a 48 MB hard disk image takes minutes: not a stalled handler
    }
    fclose(f);
    int rc = link_fwup_end(10000);
    snprintf(status, n, "%s", st); have_catalog = false;
    if (rc == 0 && rom) {   // "done N bytes as #I": a listed ROM gets its type from the database (source db)
        const char *h = strstr(st, "#"); int t = romdb_lookup(crc);
        if (h && t) { char c2[32], o2[64]; snprintf(c2, sizeof c2, "shelf type %d %d db", atoi(h + 1), t); reply_ok(c2, o2, sizeof o2, 3000); have_catalog = false; }
    }
    return rc == 0;
}
// POST /api/romdb: look up every cached ROM in the database and store what it says, except those set by hand (user), known by
// content (known) or by file name (name): a guess, a learned type and an older database verdict all yield to the table. Returns
// "ok N set" (entries whose type changed or got the db source).
bool cache_romdb_apply(char *status, size_t n) {
    cache_catalog_json(true); int set = 0;
    for (int i = 0; i < 64; i++) {
        const char *o = find_entry(i); if (!o) continue;
        const char *e = strchr(o, '}'); if (!e) continue;
        if (field_u(o, "lines")) continue;
        uint32_t type = field_u(o, "type"); if (type == 9 || type == 10) continue;
        const char *ts = strstr(o, "\"tsrc\":\""); if (ts && ts < e && (!strncmp(ts + 8, "user", 4) || !strncmp(ts + 8, "known", 5) || !strncmp(ts + 8, "name", 4))) continue;   // set by hand or known: leave it
        bool is_db = ts && ts < e && !strncmp(ts + 8, "db\"", 3);
        const char *cp = strstr(o, "\"crc\":\""); if (!cp || cp > e) continue;
        int t = romdb_lookup((uint32_t)strtoul(cp + 7, NULL, 16)); if (!t || ((uint32_t)t == type && is_db)) continue;   // not listed, or already exactly this
        char c2[32], o2[64]; snprintf(c2, sizeof c2, "shelf type %d %d db", i, t); if (reply_ok(c2, o2, sizeof o2, 3000)) set++;
    }
    have_catalog = false; snprintf(status, n, "ok %d set", set); return true;
}
bool cache_uncache(const char *path, char *status, size_t n) {
    int i = cache_lookup(path, NULL, NULL, NULL); char cmd[32], out[64];
    if (i < 0) { snprintf(status, n, "err not cached"); return false; }
    snprintf(cmd, sizeof cmd, "shelf del %d", i);
    bool ok = reply_ok(cmd, out, sizeof out, 3000); snprintf(status, n, "%s", out); have_catalog = false; return ok;
}

// ---- mount / eject ------------------------------------------------------------------------------
// Slot cell names accepted by the RP: "1", "2" (cartridge slots) or "P-S" (expanded slot P, secondary S).
static bool cell_ok(const char *t) { size_t l = strlen(t); return (l == 1 && t[0] >= '0' && t[0] <= '3') || (l == 3 && t[0] >= '0' && t[0] <= '3' && t[1] == '-' && t[2] >= '0' && t[2] <= '3'); }
static void hist_add(const char *path);
bool cache_mount(const char *path, const char *target, int type, char *status, size_t n) {
    char full[256], cmd[48], out[96]; uint32_t csize = 0, cmtime = 0;
    if (!sd_path_ok(path) || !target || !target[0]) { snprintf(status, n, "err bad path or target"); return false; }
    snprintf(full, sizeof full, MOUNT "%s", path);
    struct stat sb; if (stat(full, &sb) != 0) { snprintf(status, n, "err file not found on the card"); return false; }
    int dirty = 0; int idx = cache_lookup(path, &csize, &cmtime, &dirty);
    bool stale = idx < 0 || (!dirty && (csize != (uint32_t)sb.st_size || cmtime != (uint32_t)sb.st_mtime));   // not cached, or the card copy changed (a dirty entry is newer than the card: keep it)
    bool hdd = type == 10 || img_type_for(path, (long)sb.st_size) == 10;
    if (hdd && stale) {
        // Hard disk images are not imported: the RP caches 64 KiB lines of the card file on demand (hdcache.c, `?rd`).
        // Register the entry (size + mtime make the image id) and mount it right away.
        char rc[320], ro[96]; snprintf(rc, sizeof rc, "shelf reg %ld 10 %lu %s", (long)sb.st_size, (unsigned long)sb.st_mtime, path);
        if (link_command(rc, ro, sizeof ro, 5000) <= 0 || strncmp(ro, "done", 4)) { snprintf(status, n, "%s", ro[0] ? ro : "err shelf reg"); return false; }
        have_catalog = false; idx = cache_lookup(path, NULL, NULL, NULL);
        if (idx < 0) { snprintf(status, n, "err cache lookup after reg"); return false; }
    } else if (stale) {
        if (!cache_import(path, status, n)) return false;
        for (int tries = 0; tries < 5; tries++) {                       // the RP is still saving its catalog: give it a moment
            have_catalog = false; idx = cache_lookup(path, NULL, NULL, NULL);
            if (idx >= 0) break;
            vTaskDelay(pdMS_TO_TICKS(400));
        }
        if (idx < 0) { snprintf(status, n, "err cache lookup after import"); return false; }
    }
    if (type >= 0 && type != 9 && img_type_for(path, (long)sb.st_size) == 0) {   // ROM mapper chosen by the user (0 = auto)
        char tc[48], to[32]; snprintf(tc, sizeof tc, "shelf type %d %d", idx, type);
        if (!reply_ok(tc, to, sizeof to, 3000)) { snprintf(status, n, "%s", to); return false; }
    }
    bool disk = target[0] == 'A' || target[0] == 'B' || target[0] == 'V' || target[0] == 'P';
    if (disk) snprintf(cmd, sizeof cmd, "fd %s virtual %d", target, idx);
    else if (cell_ok(target)) snprintf(cmd, sizeof cmd, "cart set %s %d", target, idx);
    else { snprintf(status, n, "err target A|B|V1..V6|1|2|P-S"); return false; }
    bool ok = reply_ok(cmd, out, sizeof out, 8000); snprintf(status, n, "%s", out);
    if (ok && disk) hist_add(path);
    return ok;
}
// Built-in ROM override (turboR BIOS set): make sure the card file is in the cache, then `rom ROLE idx`.
// An empty path clears the override.
bool cache_rom(const char *role, const char *path, char *status, size_t n) {
    char full[256], cmd[48], out[160]; uint32_t csize = 0, cmtime = 0;
    if (!role || (strcmp(role, "main") && strcmp(role, "sub") && strcmp(role, "kanji") && strcmp(role, "firm"))) { snprintf(status, n, "err role main|sub|kanji|firm"); return false; }
    if (!path || !path[0]) { snprintf(cmd, sizeof cmd, "rom %s none", role); bool ok = reply_ok(cmd, out, sizeof out, 5000); snprintf(status, n, "%s", out); return ok; }
    if (!sd_path_ok(path)) { snprintf(status, n, "err bad path"); return false; }
    snprintf(full, sizeof full, MOUNT "%s", path);
    struct stat sb; if (stat(full, &sb) != 0) { snprintf(status, n, "err file not found on the card"); return false; }
    int dirty = 0; int idx = cache_lookup(path, &csize, &cmtime, &dirty);
    if (idx < 0 || (!dirty && (csize != (uint32_t)sb.st_size || cmtime != (uint32_t)sb.st_mtime))) {
        if (!cache_import(path, status, n)) return false;
        for (int tries = 0; tries < 5; tries++) { have_catalog = false; idx = cache_lookup(path, NULL, NULL, NULL); if (idx >= 0) break; vTaskDelay(pdMS_TO_TICKS(400)); }
        if (idx < 0) { snprintf(status, n, "err cache lookup after import"); return false; }
    }
    snprintf(cmd, sizeof cmd, "rom %s %d", role, idx);
    bool ok = reply_ok(cmd, out, sizeof out, 8000); snprintf(status, n, "%s", out); return ok;
}
// ---- turboR ROM set: fixed files, applied by themselves ------------------------------------------------
// /vz80/turbor/{MAIN,SUB,KANJI,TITLE}.ROM (the names TRDUMP writes; TITLE = its S03P1.ROM, slot 0-3 page 1). GET /api/turbor
// compares the card with what the RP has (`rom`, `cart`) and makes them agree: a file that is there with the right
// size is imported and set (rom role / cart set 0-3 page 1), one that went away is unset again - but only when the RP
// setting pointed at this very file, so a ROM chosen by hand elsewhere is left alone. The title ROM can only be
// mounted at 0-3 in turboR mode (cart.c refuses otherwise), so that step waits for machine == 1. Runs in the httpd
// task (cache_import needs it). 2026-11-10.
#define TR_DIR "/vz80/turbor"
// The whole firmware ROM (TRDUMP FIRM: A1GTFIRM.ROM 4 MB from an FS-A1GT, A1STFIRM.ROM 2 MB from an FS-A1ST) holds every
// built-in ROM as 8 KB blocks, so with it the four files below are not needed: the RP cuts MAIN / SUB / KANJI / the title
// ROM out of it and mounts the rest as the slot 3-3 Panasonic MegaROM (Cockpit, MSX-JE, MSX-View). The four single files
// still work on their own; the firmware ROM wins over them (GT, then ST, then the single files; 2026-11-12).
#define TR_FIRM_GT "A1GTFIRM.ROM"
#define TR_FIRM_ST "A1STFIRM.ROM"
#define TR_FIRM_MIN 0x80000u
static const struct { const char *role, *file; uint32_t size; bool req; } tr_roles[4] = {   // req: turboR does not boot without it (or the firmware ROM)
    { "main", "MAIN.ROM", 0x8000, true }, { "sub", "SUB.ROM", 0x4000, true }, { "kanji", "KANJI.ROM", 0x8000, true }, { "title", "TITLE.ROM", 0x4000, true } };
static bool json_role_str(const char *j, const char *role, const char *key, char *out, size_t n) {   // "role":{...,"key":"value"...}
    char k[24]; snprintf(k, sizeof k, "\"%s\":{", role); const char *p = strstr(j, k); if (!p) return false;
    const char *e = strchr(p, '}'); snprintf(k, sizeof k, "\"%s\":", key); const char *v = strstr(p, k); if (!v || (e && v > e)) return false;
    v += strlen(k); if (*v == '"') { v++; size_t i = 0; while (*v && *v != '"' && i + 1 < n) out[i++] = *v++; out[i] = 0; }
    else { size_t i = 0; while (*v && *v != ',' && *v != '}' && i + 1 < n) out[i++] = *v++; out[i] = 0; }
    return true;
}
static int cart_shelf_at(const char *cart, const char *slot, bool pending) {   // shelf index of the cart in this cell: running ("slots") or queued for the next start ("pending"); -1 if none
    const char *pend = strstr(cart, "\"pending\":"); if (pending && !pend) return -1;
    char k[24]; snprintf(k, sizeof k, "\"slot\":\"%s\"", slot); const char *p = strstr(pending ? pend : cart, k); if (!p || (!pending && pend && p > pend)) return -1;
    const char *e = strchr(p, '}'), *v = strstr(p, "\"shelf\":"); if (!v || (e && v > e)) return -1;
    return atoi(v + 8);
}
int cache_turbor_json(char *out, size_t n) {
    static char rom[768], cart[2000], st[200], path[64], cur[224]; struct stat sb;
    bool changed = false; int rc;
    if ((rc = link_command("rom", rom, sizeof rom, 3000)) <= 0) rom[0] = 0;
    if (link_command("cart", cart, sizeof cart, 3000) <= 0) cart[0] = 0;
    int machine = -1; if (json_role_str(rom, "", "machine", cur, sizeof cur)) machine = atoi(cur); else { const char *m = strstr(rom, "\"machine\":"); if (m) machine = atoi(m + 10); }
    struct { bool found, ok, applied, live; uint32_t fsize; char err[120]; } r[5]; memset(r, 0, sizeof r);
    // the firmware ROM first: GT, else ST; applied as `rom firm`, dropped again when the file went away
    char fpath[64] = ""; const char *ffile = "";
    for (int k = 0; k < 2 && !r[4].found; k++) {
        ffile = k == 0 ? TR_FIRM_GT : TR_FIRM_ST; snprintf(fpath, sizeof fpath, TR_DIR "/%s", ffile);
        char full[256]; snprintf(full, sizeof full, MOUNT "%s", fpath);
        r[4].found = sd_mounted() && stat(full, &sb) == 0 && S_ISREG(sb.st_mode); r[4].fsize = r[4].found ? (uint32_t)sb.st_size : 0;
    }
    if (!r[4].found) { ffile = TR_FIRM_GT; snprintf(fpath, sizeof fpath, TR_DIR "/%s", ffile); }
    r[4].ok = r[4].found && r[4].fsize >= TR_FIRM_MIN && r[4].fsize <= 0x400000;
    cur[0] = 0; json_role_str(rom, "firm", "path", cur, sizeof cur);
    if (r[4].ok && machine == 1 && strcmp(cur, fpath)) { if (cache_rom("firm", fpath, st, sizeof st)) changed = true; else strlcpy(r[4].err, st, sizeof r[4].err); }
    else if (!r[4].found && cur[0] && !strncmp(cur, TR_DIR "/", strlen(TR_DIR) + 1)) { if (cache_rom("firm", "", st, sizeof st)) changed = true; }
    bool fw_on = r[4].ok && machine == 1 && !r[4].err[0];   // the firmware ROM takes every role: the single files are not applied (and unset if they were)
    for (int i = 0; i < 4; i++) {
        snprintf(path, sizeof path, TR_DIR "/%s", tr_roles[i].file);
        char full[256]; snprintf(full, sizeof full, MOUNT "%s", path);
        r[i].found = sd_mounted() && stat(full, &sb) == 0 && S_ISREG(sb.st_mode); r[i].fsize = r[i].found ? (uint32_t)sb.st_size : 0;
        r[i].ok = r[i].found && r[i].fsize == tr_roles[i].size;
        if (i < 3) {
            cur[0] = 0; json_role_str(rom, tr_roles[i].role, "path", cur, sizeof cur);
            if (r[i].ok && machine == 1 && !fw_on && strcmp(cur, path)) { if (cache_rom(tr_roles[i].role, path, st, sizeof st)) changed = true; else strlcpy(r[i].err, st, sizeof r[i].err); }   // only in turboR mode: `set machine 0` drops the set
            else if ((!r[i].found || fw_on) && !strcmp(cur, path)) { if (cache_rom(tr_roles[i].role, "", st, sizeof st)) changed = true; }
        } else {
            int idx = cache_find(path), live = cart_shelf_at(cart, "0-3", false), pend = cart_shelf_at(cart, "0-3", true);
            int at = pend >= 0 ? pend : live;   // what the next start will have
            if (r[i].ok && machine == 1 && !fw_on && (idx < 0 || at != idx)) { if (cache_mount(path, "0-3", 1, st, sizeof st)) changed = true; else strlcpy(r[i].err, st, sizeof r[i].err); }
            else if ((!r[i].found || fw_on) && at >= 0 && at == idx) { if (cache_eject("0-3", st, sizeof st)) changed = true; }
        }
    }
    if (changed) { have_catalog = false; if (link_command("rom", rom, sizeof rom, 3000) <= 0) rom[0] = 0; if (link_command("cart", cart, sizeof cart, 3000) <= 0) cart[0] = 0; }
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, TR_DIR "/%s", tr_roles[i].file);
        cur[0] = 0; json_role_str(rom, tr_roles[i].role, "path", cur, sizeof cur); r[i].applied = !strcmp(cur, path);
        cur[0] = 0; json_role_str(rom, tr_roles[i].role, "live", cur, sizeof cur); r[i].live = r[i].applied && !strcmp(cur, "true");
    }
    { snprintf(path, sizeof path, TR_DIR "/%s", tr_roles[3].file); int idx = cache_find(path), live = cart_shelf_at(cart, "0-3", false), pend = cart_shelf_at(cart, "0-3", true);
      r[3].applied = idx >= 0 && (pend >= 0 ? pend : live) == idx; r[3].live = idx >= 0 && live == idx && (pend < 0 || pend == idx); }
    cur[0] = 0; json_role_str(rom, "firm", "path", cur, sizeof cur); r[4].applied = r[4].found && !strcmp(cur, fpath);
    cur[0] = 0; json_role_str(rom, "firm", "live", cur, sizeof cur); r[4].live = r[4].applied && !strcmp(cur, "true");
    int o = snprintf(out, n, "{\"dir\":\"%s\",\"machine\":%d,\"rp\":%s,\"firm\":{\"file\":\"%s\",\"alt\":\"%s\",\"found\":%s,\"fsize\":%lu,\"ok\":%s,\"applied\":%s,\"live\":%s,\"err\":\"%s\"},\"roles\":[",
                     TR_DIR, machine, rc > 0 ? "true" : "false", ffile, r[4].found ? "" : TR_FIRM_ST, r[4].found ? "true" : "false", (unsigned long)r[4].fsize,
                     r[4].ok ? "true" : "false", r[4].applied ? "true" : "false", r[4].live ? "true" : "false", r[4].err);
    for (int i = 0; i < 4 && o < (int)n; i++)
        o += snprintf(out + o, n - o, "%s{\"role\":\"%s\",\"file\":\"%s\",\"size\":%lu,\"req\":%s,\"found\":%s,\"fsize\":%lu,\"ok\":%s,\"applied\":%s,\"live\":%s,\"err\":\"%s\"}", i ? "," : "",
                      tr_roles[i].role, tr_roles[i].file, (unsigned long)tr_roles[i].size, tr_roles[i].req ? "true" : "false", r[i].found ? "true" : "false", (unsigned long)r[i].fsize,
                      r[i].ok ? "true" : "false", r[i].applied ? "true" : "false", r[i].live ? "true" : "false", r[i].err);
    if (o < (int)n) o += snprintf(out + o, n - o, "]}");
    return o;
}
// Mount history (disk images only): newest first, 10 entries, kept in NVS so every browser sees the same list.
#include "nvs.h"
#define HIST_N 10
static void hist_add(const char *path) {
    nvs_handle_t h; if (nvs_open("vz80", NVS_READWRITE, &h) != ESP_OK) return;
    static char buf[HIST_N * 208 + 8], out[HIST_N * 208 + 8]; size_t len = sizeof buf; buf[0] = 0;
    if (nvs_get_str(h, "hist", buf, &len) != ESP_OK) buf[0] = 0;
    size_t o = 0; o += snprintf(out + o, sizeof out - o, "%s\n", path); int cnt = 1;
    for (char *p = buf; *p && cnt < HIST_N; ) { char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p); if (l && !(l == strlen(path) && !strncmp(p, path, l))) { o += snprintf(out + o, sizeof out - o, "%.*s\n", (int)l, p); cnt++; } if (!e) { break; } p = e + 1; }
    nvs_set_str(h, "hist", out); nvs_commit(h); nvs_close(h);
}
int cache_hist_json(char *out, size_t n) {
    nvs_handle_t h; static char buf[HIST_N * 208 + 8]; buf[0] = 0; size_t len = sizeof buf;
    if (nvs_open("vz80", NVS_READONLY, &h) == ESP_OK) { if (nvs_get_str(h, "hist", buf, &len) != ESP_OK) buf[0] = 0; nvs_close(h); }
    size_t o = 0; o += snprintf(out + o, n - o, "{\"hist\":["); bool first = true;
    for (char *p = buf; *p; ) { char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l) { o += snprintf(out + o, n - o, "%s\"", first ? "" : ","); first = false; for (size_t i = 0; i < l && o < n - 8; i++) { char c = p[i]; if (c == '"' || c == '\\') { out[o++] = '\\'; } out[o++] = c; } out[o] = 0; o += snprintf(out + o, n - o, "\""); }
        if (!e) { break; } p = e + 1; }
    o += snprintf(out + o, n - o, "]}\n"); return (int)o;
}
bool cache_vd(const char *op, const char *arg, char *status, size_t n) {
    char cmd[64], out[160];
    if (!op || !arg || !*op || !*arg || strlen(arg) > 24) { snprintf(status, n, "err vd op=add|del|order"); return false; }
    snprintf(cmd, sizeof cmd, "vd %s %s", op, arg);
    bool ok = reply_ok(cmd, out, sizeof out, 5000); snprintf(status, n, "%s", out); return ok;
}
bool cache_fdswap(const char *a, const char *b, char *status, size_t n) {
    char cmd[40], out[96]; snprintf(cmd, sizeof cmd, "fd swap %s %s", a, b);
    bool ok = reply_ok(cmd, out, sizeof out, 5000); snprintf(status, n, "%s", out); return ok;
}
bool cache_eject(const char *target, char *status, size_t n) {
    char cmd[32], out[64];
    if (target && (target[0] == 'A' || target[0] == 'B' || target[0] == 'V' || target[0] == 'P')) snprintf(cmd, sizeof cmd, "fd %s eject", target);
    else if (target && cell_ok(target)) snprintf(cmd, sizeof cmd, "cart eject %s", target);
    else { snprintf(status, n, "err target A|B|V1..V6|1|2|P-S"); return false; }
    bool ok = reply_ok(cmd, out, sizeof out, 8000); snprintf(status, n, "%s", out); return ok;
}

// ---- copy-back of virtual floppy writes ----------------------------------------------------------
// Every 2 s: `fdsync` hands over dirty sectors (516-byte records: shelf idx, sector, data), written to
// the card file at sector * 512. When none are left and an entry still carries the persisted dirty
// flag, the whole image is copied back once (`shelf get`) unless every write since the flag went up
// passed through here, then the flag is cleared (`shelf dirty I 0`).
static bool written_ok[64], write_fail[64];
static uint32_t last_negs;
static void note_mtime(int idx, const char *full) {   // the copy-back changed the card file: refresh the cached mtime so the entry stays "fresh"
    struct stat sb; char cmd[40], out[32];
    if (stat(full, &sb) != 0) return;
    snprintf(cmd, sizeof cmd, "shelf mtime %d %lu", idx, (unsigned long)sb.st_mtime);
    if (reply_ok(cmd, out, sizeof out, 3000)) have_catalog = false;
}
static bool write_sectors(int idx, const uint8_t *rec, int count) {
    char path[208], full[256]; if (!cache_entry(idx, path, sizeof path, NULL, NULL, NULL)) return false;
    snprintf(full, sizeof full, MOUNT "%s", path);
    FILE *f = fopen(full, "r+b"); if (!f) return false;
    bool ok = true;
    for (int i = 0; i < count; i++) {
        const uint8_t *r = rec + i * 516; uint32_t sector = r[2] | (r[3] << 8);
        if (fseek(f, (long)sector * 512, SEEK_SET) != 0 || fwrite(r + 4, 1, 512, f) != 512) { ok = false; char cmd[32], out[32]; snprintf(cmd, sizeof cmd, "fddirty %d %lu", idx, (unsigned long)sector); link_command(cmd, out, sizeof out, 1000); }
    }
    fclose(f); note_mtime(idx, full); return ok;
}
static bool write_block(int idx, const uint8_t *rec) {   // hdsync record: shelf, pad[3], u32 block, 4096 bytes
    char path[208], full[256]; if (!cache_entry(idx, path, sizeof path, NULL, NULL, NULL)) return false;
    snprintf(full, sizeof full, MOUNT "%s", path);
    uint32_t block; memcpy(&block, rec + 4, 4);
    FILE *f = fopen(full, "r+b"); if (!f) return false;
    bool ok = fseek(f, (long)block * 4096, SEEK_SET) == 0 && fwrite(rec + 8, 1, 4096, f) == 4096;
    if (!ok) { char cmd[32], out[32]; snprintf(cmd, sizeof cmd, "hddirty %d %lu", idx, (unsigned long)block); link_command(cmd, out, sizeof out, 1000); }
    fclose(f); note_mtime(idx, full); return ok;
}
static bool full_copy_back(int idx) {
    // The link has no flow control, so the body is pulled in 8 KB requests (each answered "bin 8192" + data).
    char path[208], full[256]; uint32_t size = 0; if (!cache_entry(idx, path, sizeof path, &size, NULL, NULL)) return false;
    snprintf(full, sizeof full, MOUNT "%s", path);
    FILE *f = fopen(full, "r+b"); if (!f) { ESP_LOGW(TAG, "copy-back %s: cannot open", path); return false; }
    static uint8_t buf[2048]; bool ok = true;
    for (uint32_t off = 0; off < size && ok; off += 8192) {
        uint32_t want = size - off < 8192 ? size - off : 8192;
        char cmd[40]; snprintf(cmd, sizeof cmd, "shelf get %d %lu %lu", idx, (unsigned long)off, (unsigned long)want);
        // link_negotiate() (every 5 s) raises neg_wanted, which makes link_binary_begin() refuse at once;
        // a whole image takes longer than that, so wait for the negotiation to pass instead of failing.
        uint32_t total; StreamBufferHandle_t sb = NULL;
        for (int tries = 0; tries < 40 && !(sb = link_binary_begin(cmd, &total, 3000)); tries++) { if (!link_healthy()) break; vTaskDelay(pdMS_TO_TICKS(100)); }
        if (!sb) { ESP_LOGW(TAG, "copy-back %s: no bin header at %lu (%s)", path, (unsigned long)off, link_last_reply()); ok = false; break; }
        if (total != want) { ESP_LOGW(TAG, "copy-back %s: bin %lu, wanted %lu at %lu", path, (unsigned long)total, (unsigned long)want, (unsigned long)off); ok = false; }
        uint32_t left = ok ? total : 0;
        while (left) { size_t k = xStreamBufferReceive(sb, buf, left < sizeof buf ? left : sizeof buf, pdMS_TO_TICKS(2000)); if (!k) { ESP_LOGW(TAG, "copy-back %s: short read, %lu left at %lu", path, (unsigned long)left, (unsigned long)off); ok = false; break; } if (fwrite(buf, 1, k, f) != k) { ESP_LOGW(TAG, "copy-back %s: card write failed at %lu", path, (unsigned long)off); ok = false; } left -= k; }
        link_binary_end(ok ? 2000 : 200);
        if (!ok) break;
        if (off % (8192 * 16) == 0) vTaskDelay(1);   // let UI commands through now and then
    }
    fclose(f); if (ok) note_mtime(idx, full);
    ESP_LOGI(TAG, "copy-back %s: %s", path, ok ? "ok" : "FAILED");
    return ok;
}
// Battery SRAM of ASCII+SRAM cartridges (RP `csram`): once per mount the card's <rom>.srm goes in (or the blank SRAM stands),
// and whenever the cartridge wrote to it the whole SRAM (2 / 8 KB) is pulled and written to that file. 2026-11-12.
static void sram_sync(void) {
    static char js[640]; if (link_command("csram", js, sizeof js, 2000) <= 0 || js[0] != '[') return;
    for (const char *o = strstr(js, "{\"i\":"); o; o = strstr(o + 1, "{\"i\":")) {
        int i = (int)field_u(o, "i"), shelf = (int)field_u(o, "shelf"); uint32_t size = field_u(o, "size"); bool dirty = field_u(o, "dirty") != 0, loaded = field_u(o, "loaded") != 0;
        char path[208], full[256], cmd[48], out[64]; if (!cache_entry(shelf, path, sizeof path, NULL, NULL, NULL) || !size || size > 32768) continue;
        snprintf(full, sizeof full, MOUNT "%s.srm", path);
        if (!loaded) {
            struct stat sb; FILE *f = (stat(full, &sb) == 0 && (uint32_t)sb.st_size == size) ? fopen(full, "rb") : NULL;
            if (!f) { snprintf(cmd, sizeof cmd, "csram init %d", i); reply_ok(cmd, out, sizeof out, 2000); ESP_LOGI(TAG, "sram #%d: no %s, blank", i, full); continue; }
            snprintf(cmd, sizeof cmd, "csram put %d %lu", i, (unsigned long)size); char st[96];
            if (link_push_begin(cmd, st, sizeof st)) { fclose(f); ESP_LOGW(TAG, "sram #%d: put refused (%s)", i, st); continue; }
            bool ok = true; for (uint32_t got = 0; got < size && ok; ) { size_t k = fread(iobuf, 1, 4096, f); if (!k || link_fwup_piece(iobuf, k, 5000)) ok = false; got += k; }
            fclose(f); int rc = link_fwup_end(5000); ESP_LOGI(TAG, "sram #%d: %s put %s", i, full, ok && rc == 0 ? "ok" : "FAILED");
            continue;
        }
        if (!dirty) continue;
        FILE *f = fopen(full, "wb"); if (!f) { ESP_LOGW(TAG, "sram #%d: cannot write %s", i, full); continue; }
        bool ok = true; static uint8_t buf[1024];
        for (uint32_t off = 0; off < size && ok; off += 4096) {
            uint32_t want = size - off < 4096 ? size - off : 4096, total; snprintf(cmd, sizeof cmd, "csram get %d %lu %lu", i, (unsigned long)off, (unsigned long)want);
            StreamBufferHandle_t sb = link_binary_begin(cmd, &total, 3000); if (!sb || total != want) { if (sb) link_binary_end(200); ok = false; break; }
            uint32_t left = total; while (left) { size_t k = xStreamBufferReceive(sb, buf, left < sizeof buf ? left : sizeof buf, pdMS_TO_TICKS(2000)); if (!k) { ok = false; break; } if (fwrite(buf, 1, k, f) != k) ok = false; left -= k; }
            link_binary_end(ok ? 2000 : 200);
        }
        fclose(f);
        if (ok) { snprintf(cmd, sizeof cmd, "csram clean %d", i); reply_ok(cmd, out, sizeof out, 2000); }
        ESP_LOGI(TAG, "sram #%d: %s written %s", i, full, ok ? "ok" : "FAILED");
    }
}
static void sync_task(void *arg) {
    static uint8_t recs[8 * 516]; static bool busy_round;   // something was copied last round: go again at once (a drained hard disk used to take 2 s per 4 KB block)
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(busy_round ? 20 : 2000)); busy_round = false;
        if (!link_healthy() || !sd_mounted()) continue;
        sram_sync();
        uint32_t negs = link_resyncs();
        if (negs != last_negs) { last_negs = negs; memset(written_ok, 0, sizeof written_ok); }   // the RP rebooted (baud re-synced): its bitmap is gone
        uint32_t total; StreamBufferHandle_t sb = link_binary_begin("fdsync", &total, 2000);
        if (!sb) continue;
        uint32_t left = total; bool ok = true; int count = 0;
        while (left && count * 516 < (int)sizeof recs) {   // the stream buffer wakes us on the first byte: gather a whole record
            size_t got = 0;
            while (got < 516) { size_t k = xStreamBufferReceive(sb, recs + count * 516 + got, 516 - got, pdMS_TO_TICKS(2000)); if (!k) break; got += k; }
            if (got != 516) { ok = false; break; }
            left -= 516; count++;
        }
        link_binary_end(ok ? 2000 : 200);
        if (!ok) { ESP_LOGW(TAG, "fdsync: %lu of %lu bytes lost", (unsigned long)left, (unsigned long)total); continue; }
        if (count) ESP_LOGI(TAG, "fdsync: %d sector(s), first idx %d sector %u", count, recs[0], recs[2] | (recs[3] << 8));
        if (count) {
            have_catalog = false;                                     // entries may have gone dirty
            for (int i = 0; i < count; ) {                            // group by entry
                int idx = recs[i * 516]; int j = i; while (j < count && recs[j * 516] == idx) j++;
                if (write_sectors(idx, recs + i * 516, j - i)) { if (!write_fail[idx]) written_ok[idx] = true; busy_round = true; } else { write_fail[idx] = true; }
                i = j;
            }
            continue;
        }
        // Hard disk rows: one 4 KB block per round (4104-byte record), until none is left.
        sb = link_binary_begin("hdsync", &total, 2000);
        if (!sb) continue;
        left = total; ok = true; size_t got = 0;
        while (left && got < 4104) { size_t k = xStreamBufferReceive(sb, recs + got, 4104 - got, pdMS_TO_TICKS(2000)); if (!k) break; got += k; left -= k; }
        if (total && got != 4104) ok = false;
        link_binary_end(ok ? 2000 : 200);
        if (!ok) { ESP_LOGW(TAG, "hdsync: %lu of %lu bytes lost", (unsigned long)left, (unsigned long)total); continue; }
        if (total) {
            int idx = recs[0]; uint32_t block; memcpy(&block, recs + 4, 4);
            have_catalog = false;
            if (write_block(idx, recs)) { if (!write_fail[idx]) written_ok[idx] = true; busy_round = true; } else { write_fail[idx] = true; ESP_LOGW(TAG, "hdsync: block %lu of #%d failed", (unsigned long)block, idx); }
            continue;
        }
        // Nothing pending: clear persisted flags (full copy first if this session did not see every write).
        cache_catalog_json(true);
        for (int idx = 0; idx < 64; idx++) {
            char path[208]; int dirty = 0; if (!cache_entry(idx, path, sizeof path, NULL, NULL, &dirty) || !dirty) continue;
            if (!entry_lines(idx) && (!written_ok[idx] || write_fail[idx])) { ESP_LOGI(TAG, "copy-back %s: whole image (seen=%d fail=%d)", path, written_ok[idx], write_fail[idx]); if (!full_copy_back(idx)) continue; }   // a line-cached hard disk has no whole copy: hdsync drains its dirty granules, the RP keeps the flag until none is left
            char cmd[32], out[32]; snprintf(cmd, sizeof cmd, "shelf dirty %d 0", idx);
            if (reply_ok(cmd, out, sizeof out, 3000)) { written_ok[idx] = false; write_fail[idx] = false; have_catalog = false; }
        }
    }
}
void cache_start(void) { xTaskCreate(sync_task, "fdsync", 6144, NULL, 2, NULL); }
