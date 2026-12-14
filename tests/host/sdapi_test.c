// Host test of the MSX-side SD card API (docs/sdapi.md): the RP2350's sdapi.c and the ESP32's sd_list_bin() compiled
// natively and joined where the link would be. A temporary directory stands in for the card. Checks the listing pages,
// the Shift_JIS <-> UTF-8 conversion in both directions, the argument checks and the job states; the link itself, the
// mount on the ESP32 and the port decoding in vzdisk.c are not covered.   make sdapi_test && ./sdapi_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <dirent.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#define FL
#define SJIS_SECTION
#define VZ80_VERSION "test"
uint32_t fake_ms;
// ---- the ESP32 side: sd_list_bin() cut out of sd.c by the Makefile ----
static char MOUNT_DIR[256]; static bool mounted = true;
#define MOUNT_PREFIX MOUNT_DIR
#include "sd_list_bin.inc"
// ---- stand-ins for the rest of the RP2350 firmware ----
#include "shelf.h"
#include "fdc.h"
static char last_req[600]; static int fail_link, rebooted, ejected_fd = -1, ejected_cart = -1; static uint8_t mount_reply = 0;
int link_query(const char *req, uint8_t *dst, uint32_t cap, unsigned timeout_ms) {
    (void)timeout_ms; snprintf(last_req, sizeof last_req, "%s", req);
    if (fail_link) return -1;
    if (!strncmp(req, "ls ", 3)) { char *e; unsigned long st = strtoul(req + 3, &e, 10); while (*e == ' ') e++; return sd_list_bin(e, (unsigned)st, dst, cap); }
    if (!strncmp(req, "mount ", 6)) { dst[0] = mount_reply; return 1; }
    return -1;
}
void hdcache_hold(void) {} void hdcache_release(void) {}
static shelf_ent_t ents[2] = { { .path = "/games/\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.dsk" }, { .path = "/roms/GAME.ROM" } };
const shelf_ent_t *shelf_get(int i) { return i >= 0 && i < 2 ? &ents[i] : NULL; }
int fdc_unit_by_name(const char *s) { static const char *n[] = { "A", "B", "V1", "V2" }; for (int i = 0; i < 4; i++) if (!strcmp(s, n[i])) return i; return -1; }
const char *fdc_unit_name(int d) { static const char *n[] = { "A", "B", "V1", "V2" }; return n[d]; }
bool fdc_unit_info(int d, int *kind, int *state, int *shelf) {
    if (d > 3) return false;
    *kind = d == 3 ? VK_HDD : VK_FDD; *state = d == 0 ? 2 : d == 1 ? 3 : d == 2 ? 1 : 0; *shelf = d == 2 ? 0 : -1; return true;
}
void fdc_eject(int d) { ejected_fd = d; }
bool fdc_restart_needed(void) { return false; }
bool cart_parse_cell(const char *t, int *p, int *s) {
    size_t l = strlen(t); if (l == 1 && t[0] >= '0' && t[0] <= '3') { *p = t[0] - '0'; *s = 0; return true; }
    if (l == 3 && t[1] == '-') { *p = t[0] - '0'; *s = t[2] - '0'; return true; } return false;
}
void cart_eject(int p, int s) { ejected_cart = p * 4 + s; }
static bool cart_restart;
bool cart_restart_needed(void) { return cart_restart; }
bool cart_pending_info(int p, int s, int *shelf, uint8_t *type, uint8_t *pages) { (void)type; (void)pages; if (p == 2 && s == 1) { *shelf = 1; return true; } return false; }
bool msx_slot_expanded(int p) { return p == 2; }
bool msx_slot_exp_restart_needed(void) { return false; }
void msx_request_start_after_reboot(void) {}
void crash_mark_planned_reboot(void) {}
void watchdog_reboot(uint32_t a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; rebooted++; }
#include "../../firmware/rp2350/src/sdapi.c"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static void touch(const char *name, int size) { char p[600]; snprintf(p, sizeof p, "%s/%s", MOUNT_DIR, name); FILE *f = fopen(p, "wb"); for (int i = 0; i < size; i++) fputc(0, f); fclose(f); }
static uint8_t buf[512];
static void args(int off, const char *s) { memset(buf + off, 0xEE, 512 - off); strcpy((char *)buf + off, s); }   // junk after the string: the terminator must be honoured
// all pages of PATH (Shift_JIS); returns the number of entries, prints nothing; finds `want` (Shift_JIS name) -> its attribute and size
static int list_all(const char *path, const char *want, int *attr, uint32_t *size, int *pages) {
    unsigned start = 0; int total = 0; *attr = -1; if (pages) *pages = 0;
    for (;;) {
        buf[0] = (uint8_t)start; buf[1] = (uint8_t)(start >> 8); args(2, path);
        uint8_t st = sdapi_cmd(0x11, buf); if (st) return -(int)st;
        if (pages) (*pages)++;
        int o = 5;
        for (int k = 0; k < buf[1]; k++) {
            int len = buf[o + 9];
            if (want && (int)strlen(want) == len && !memcmp(buf + o + 10, want, len)) { *attr = buf[o]; *size = buf[o + 1] | buf[o + 2] << 8 | buf[o + 3] << 16 | (uint32_t)buf[o + 4] << 24; }
            o += 10 + len; total++;
        }
        CHECK(o <= 512);
        if (!(buf[2] & 1)) return total;
        start = buf[3] | buf[4] << 8;
    }
}
int main(void) {
    snprintf(MOUNT_DIR, sizeof MOUNT_DIR, "/tmp/sdapi_test_%d", (int)getpid()); mkdir(MOUNT_DIR, 0755);
    char p[600];
    touch("GAME.ROM", 32768);
    touch("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.dsk", 1000);                 // 日本語.dsk
    touch("\xEF\xBD\xB6\xEF\xBE\x85.txt", 3);                                   // half-width ｶﾅ.txt
    touch("\xEF\xBD\x9E\xE3\x80\x9C.txt", 4);                                   // U+FF5E, U+301C: both -> 8160h
    touch("\xF0\x9F\x98\x80.rom", 5);                                           // an emoji: no Shift_JIS code
    snprintf(p, sizeof p, "%s/\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0", MOUNT_DIR); mkdir(p, 0755);   // ゲーム/
    touch("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0/in side.dsk", 7);
    for (int i = 0; i < 70; i++) { char n[64]; snprintf(n, sizeof n, "file-with-a-longer-name-%03d.dsk", i); touch(n, i); }
    int attr; uint32_t size = 0; int pages;
    // INFO
    CHECK(sdapi_cmd(0x10, buf) == 0 && !memcmp(buf, "VZSD", 4) && buf[4] == 1 && !strcmp((char *)buf + 6, "test"));
    // LIST: everything arrives exactly once over several pages
    int n = list_all("/", "GAME.ROM", &attr, &size, &pages);
    CHECK(n == 76); CHECK(pages > 3); CHECK(attr == 0 && size == 32768);
    n = list_all("/", "\x93\xFA\x96\x7B\x8C\xEA.dsk", &attr, &size, NULL); CHECK(attr == 0 && size == 1000);     // 日本語.dsk in Shift_JIS
    list_all("/", "\xB6\xC5.txt", &attr, &size, NULL); CHECK(attr == 0 && size == 3);                               // ｶﾅ.txt
    list_all("/", "\x81\x60\x81\x60.txt", &attr, &size, NULL); CHECK(attr == 0 && size == 4);
    list_all("/", "?.rom", &attr, &size, NULL); CHECK(attr == 0x80 && size == 5);                                     // lossy name flagged
    list_all("/", "\x83\x51\x81\x5B\x83\x80", &attr, &size, NULL); CHECK(attr == 0x10);                             // ゲーム (directory)
    // LIST of a directory named in Shift_JIS; a name with a space
    n = list_all("/\x83\x51\x81\x5B\x83\x80", "in side.dsk", &attr, &size, NULL); CHECK(n == 1 && attr == 0 && size == 7);
    CHECK(list_all("/nothing", NULL, &attr, &size, NULL) == -0x21);
    CHECK(list_all("relative", NULL, &attr, &size, NULL) == -0x22);
    CHECK(list_all("/a/../b", NULL, &attr, &size, NULL) == -0x22);
    CHECK(list_all("/\x93", NULL, &attr, &size, NULL) == -0x22);                    // a lead byte without its trail byte
    memset(buf, 'a', 512); buf[0] = buf[1] = 0; buf[2] = '/'; CHECK(sdapi_cmd(0x11, buf) == 0x22);   // no terminator
    mounted = false; CHECK(list_all("/", NULL, &attr, &size, NULL) == -0x20); mounted = true;
    fail_link = 1; CHECK(list_all("/", NULL, &attr, &size, NULL) == -2); fail_link = 0;
    // date/time of an entry: MS-DOS format, plausible (this year)
    buf[0] = buf[1] = 0; args(2, "/\x83\x51\x81\x5B\x83\x80"); sdapi_cmd(0x11, buf);
    { int date = buf[5 + 7] | buf[5 + 8] << 8; time_t now = time(NULL); struct tm t; localtime_r(&now, &t); CHECK((date >> 9) + 1980 == t.tm_year + 1900 && ((date >> 5) & 15) == t.tm_mon + 1 && (date & 31) == t.tm_mday); }
    // MOUNT: Shift_JIS path -> UTF-8 request, job states
    buf[0] = 0xFF; args(1, "V1"); strcpy((char *)buf + 4, "/\x83\x51\x81\x5B\x83\x80/\x93\xFA\x96\x7B\x8C\xEA.dsk");
    CHECK(sdapi_cmd(0x12, buf) == 0);
    CHECK(!strcmp(last_req, "mount -1 V1 /\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0/\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.dsk"));
    CHECK(sdapi_cmd(0x14, buf) == 0 && buf[0] == 1);
    buf[0] = 5; args(1, "1"); strcpy((char *)buf + 3, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0x23);          // busy
    buf[0] = 0; CHECK(sdapi_cmd(0x16, buf) == 0x23);
    sdapi_job_done(true, "ok restart needed"); cart_restart = true;
    CHECK(sdapi_cmd(0x14, buf) == 0 && buf[0] == 2 && buf[1] == 1 && !strcmp((char *)buf + 2, "ok restart needed"));
    buf[0] = 5; args(1, "2-1"); strcpy((char *)buf + 5, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0 && !strcmp(last_req, "mount 5 2-1 /GAME.ROM"));
    sdapi_job_done(true, "ok"); buf[0] = 0xFF; args(1, "v1"); strcpy((char *)buf + 4, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0 && !strcmp(last_req, "mount -1 V1 /GAME.ROM"));   // target in small letters
    sdapi_job_done(false, "err file not found on the card"); CHECK(sdapi_cmd(0x14, buf) == 0 && buf[0] == 3 && !strncmp((char *)buf + 2, "err file", 8));
    buf[0] = 0xFF; args(1, "X9"); strcpy((char *)buf + 4, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0x22);       // no such target
    buf[0] = 0xFF; args(1, "V1"); strcpy((char *)buf + 4, "GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0x22);        // relative path
    buf[0] = 0xFF; args(1, "V1"); buf[4] = '/'; memset(buf + 5, 'x', 250); buf[255] = 0; CHECK(sdapi_cmd(0x12, buf) == 0x22);   // path too long
    mount_reply = 0x23; buf[0] = 0xFF; args(1, "V1"); strcpy((char *)buf + 4, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0x23); mount_reply = 0;
    CHECK(sdapi_cmd(0x14, buf) == 0 && buf[0] == 3);                                                                   // a refused request leaves the last result
    // a mount that never reports back times out
    buf[0] = 0xFF; args(1, "V1"); strcpy((char *)buf + 4, "/GAME.ROM"); CHECK(sdapi_cmd(0x12, buf) == 0);
    fake_ms += 179000; sdapi_poll(); sdapi_cmd(0x14, buf); CHECK(buf[0] == 1);
    fake_ms += 2000; sdapi_poll(); sdapi_cmd(0x14, buf); CHECK(buf[0] == 3 && !strcmp((char *)buf + 2, "err timeout"));
    // EJECT: done by the console loop, not inside the command
    args(0, "V2"); CHECK(sdapi_cmd(0x13, buf) == 0); CHECK(ejected_fd == -1); sdapi_cmd(0x14, buf); CHECK(buf[0] == 1);
    sdapi_poll(); CHECK(ejected_fd == 3); sdapi_cmd(0x14, buf); CHECK(buf[0] == 2);
    args(0, "2-1"); CHECK(sdapi_cmd(0x13, buf) == 0); sdapi_poll(); CHECK(ejected_cart == 9); sdapi_cmd(0x14, buf); CHECK(buf[0] == 2 && !strcmp((char *)buf + 2, "ok restart needed"));
    args(0, "Q"); CHECK(sdapi_cmd(0x13, buf) == 0x22);
    // TARGETS
    buf[0] = 0; CHECK(sdapi_cmd(0x15, buf) == 0 && buf[0] == 0 && buf[1] == 9 && buf[2] == 0);
    { int o = 5; const char *names[] = { "A", "B", "V1", "V2", "1", "2-0", "2-1", "2-2", "2-3" }; int kinds[] = { 1, 1, 1, 2, 3, 3, 3, 3, 3 }, states[] = { 2, 3, 1, 0, 0, 0, 1, 0, 0 };
      for (int k = 0; k < 9; k++) {
          int nl = buf[o + 2]; CHECK(buf[o] == kinds[k] && buf[o + 1] == states[k] && nl == (int)strlen(names[k]) && !memcmp(buf + o + 3, names[k], nl));
          int pl = buf[o + 3 + nl];
          if (k == 2) CHECK(pl == 17 && !memcmp(buf + o + 4 + nl, "/games/\x93\xFA\x96\x7B\x8C\xEA.dsk", 17));
          else if (k == 6) CHECK(pl == 14 && !memcmp(buf + o + 4 + nl, "/roms/GAME.ROM", 14));
          else CHECK(pl == 0);
          o += 4 + nl + pl;
      } }
    buf[0] = 7; CHECK(sdapi_cmd(0x15, buf) == 0 && buf[1] == 2 && buf[3] == 9 && !memcmp(buf + 5 + 3, "2-2", 3));   // from entry 7
    // RESTART: from the console loop
    CHECK(sdapi_cmd(0x16, buf) == 0 && rebooted == 0); sdapi_poll(); CHECK(rebooted == 1);
    CHECK(sdapi_cmd(0x17, buf) == 12);
    snprintf(p, sizeof p, "rm -rf %s", MOUNT_DIR); if (system(p)) fails++;
    printf(fails ? "%d check(s) failed\n" : "sdapi_test: all checks passed\n", fails);
    return fails ? 1 : 0;
}
