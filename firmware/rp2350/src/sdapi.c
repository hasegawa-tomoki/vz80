#include "sdapi.h"
#include "link.h"
#include "hdcache.h"
#include "fdc.h"
#include "cart.h"
#include "shelf.h"
#include "msx.h"
#include "crash.h"
#include "sjis_tab.h"
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include <string.h>
#include <stdio.h>
// See docs/sdapi.md for the MSX side. Everything here runs in the console loop's context: the port commands from inside
// msx_service() (the Z80 core), sdapi_poll() and sdapi_job_done() between two of them.
//
// A listing is one request to the ESP32 ("?ls START PATH" -> "!rd N 0" + N bytes, the same reply form as "?rd"), answered
// while the Z80 waits in the OUT. A mount takes seconds (the image is imported over the link, with console commands to
// us on the way), so "?mount" only queues it on the ESP32's httpd task; the result comes back as the console command
// `sdjob`, and the MSX polls command 14h. Eject and restart are done here, but from the console loop (sdapi_poll): an
// image must not disappear, nor the machine restart, in the middle of the instruction that asked for it.
enum { ST_OK = 0, ST_NOT_READY = 2, ST_BAD_CMD = 12, ST_NO_CARD = 0x20, ST_NOT_FOUND = 0x21, ST_BAD_ARG = 0x22, ST_BUSY = 0x23, ST_FAILED = 0x24 };
enum { JOB_IDLE = 0, JOB_BUSY = 1, JOB_OK = 2, JOB_ERR = 3 };
#define API_VERSION 1
#define PATH_MAX_UTF8 199          // the ESP32's sd_path_ok()
// The firmware runs from RAM (copy_to_ram) and RAM is full: this file's code stays in the flash (.flashdata is the one input
// section the linker script leaves there) and runs through XIP like the shelf reads do. Nothing here is time-critical.
// A trial image (slot B) runs with the XIP window showing slot A, so the callers skip this file while slot_is_b()
// (2.0.0 as first released crashed here when updating from 1.x, 2026-12-15).
#ifndef FL
#define FL __attribute__((section(".flashdata.sdapi_code"), noinline))
#endif
static uint8_t job; static char job_msg[64]; static uint32_t job_ms;
static uint8_t pend; static char pend_target[8];   // pend: 1 eject pend_target, 2 restart
FL static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

// ---- Shift_JIS <-> UTF-8 ------------------------------------------------------------------------
FL static uint16_t uni_to_sjis(uint32_t u) {
    if (u > 0xFFFF) return 0;
    int lo = 0, hi = SJIS_MAIN_N - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; uint16_t k = SJIS_MAIN[m][0]; if (k == u) return SJIS_MAIN[m][1]; if (k < u) lo = m + 1; else hi = m - 1; }
    for (int i = 0; i < SJIS_ALT_N; i++) if (SJIS_ALT[i][0] == u) return SJIS_ALT[i][1];
    return 0;
}
FL static uint16_t sjis_to_uni(uint16_t c) { for (int i = 0; i < SJIS_MAIN_N; i++) if (SJIS_MAIN[i][1] == c) return SJIS_MAIN[i][0]; return 0; }
// n bytes of UTF-8 -> Shift_JIS; never longer than the input, so d may be s (or below it). A character without a
// Shift_JIS code becomes '?' and sets *lossy.
FL static int utf8_to_sjis(const uint8_t *s, int n, uint8_t *d, bool *lossy) {
    int o = 0;
    for (int i = 0; i < n; ) {
        uint8_t c = s[i]; uint32_t u; int len;
        if (c < 0x80) { d[o++] = c; i++; continue; }
        if ((c & 0xE0) == 0xC0) { u = c & 0x1F; len = 2; } else if ((c & 0xF0) == 0xE0) { u = c & 0x0F; len = 3; } else if ((c & 0xF8) == 0xF0) { u = c & 0x07; len = 4; } else { u = 0; len = 1; }
        if (i + len > n) len = n - i;
        for (int k = 1; k < len; k++) u = (u << 6) | (s[i + k] & 0x3F);
        i += len;
        if (u >= 0xFF61 && u <= 0xFF9F) { d[o++] = (uint8_t)(0xA1 + (u - 0xFF61)); continue; }   // half-width katakana
        uint16_t j = len > 1 ? uni_to_sjis(u) : 0;
        if (j) { d[o++] = (uint8_t)(j >> 8); d[o++] = (uint8_t)j; } else { d[o++] = '?'; *lossy = true; }
    }
    return o;
}
// NUL-terminated Shift_JIS -> UTF-8 (NUL-terminated, at most cap bytes with it); -1 = not Shift_JIS or too long
FL static int sjis_to_utf8(const uint8_t *s, const uint8_t *end, char *d, int cap) {
    int o = 0;
    for (; s < end && *s; ) {
        uint8_t c = *s++; uint32_t u;
        if (c < 0x80) u = c;
        else if (c >= 0xA1 && c <= 0xDF) u = 0xFF61 + (c - 0xA1);
        else { if (s >= end || !*s) return -1; u = sjis_to_uni((uint16_t)(c << 8 | *s++)); if (!u) return -1; }
        if (o + 4 > cap) return -1;
        if (u < 0x80) d[o++] = (char)u;
        else if (u < 0x800) { d[o++] = (char)(0xC0 | (u >> 6)); d[o++] = (char)(0x80 | (u & 0x3F)); }
        else { d[o++] = (char)(0xE0 | (u >> 12)); d[o++] = (char)(0x80 | ((u >> 6) & 0x3F)); d[o++] = (char)(0x80 | (u & 0x3F)); }
    }
    if (s >= end) return -1;   // no terminator inside the buffer
    d[o] = 0; return o;
}

// ---- requests to the ESP32 ----------------------------------------------------------------------
FL static int ask_esp(const char *req, uint8_t *dst, uint32_t cap, unsigned timeout_ms) {
    hdcache_hold();                       // a hard disk line being fetched in the background uses the same reply path: let it finish
    int r = link_query(req, dst, cap, timeout_ms);
    hdcache_release();
    return r;
}
FL static uint8_t flags(void) { return (uint8_t)((cart_restart_needed() || fdc_restart_needed() || msx_slot_exp_restart_needed()) ? 1 : 0); }
// The target name at s (NUL inside the buffer, at most 7 characters) -> t in capitals ("v1" is accepted like "V1"); NULL if it names nothing.
// Returns the byte after its terminator.
FL static const uint8_t *take_target(const uint8_t *s, const uint8_t *end, char t[8]) {
    int n = 0, p, c; while (s + n < end && s[n] && n < 8) n++;
    if (s + n >= end || n > 7) return NULL;
    for (int i = 0; i <= n; i++) t[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
    return fdc_unit_by_name(t) >= 0 || cart_parse_cell(t, &p, &c) ? s + n + 1 : NULL;
}

FL static uint8_t do_list(uint8_t *buf) {
    char req[16 + PATH_MAX_UTF8 + 4]; unsigned start = buf[0] | (buf[1] << 8);
    int n = snprintf(req, sizeof req, "ls %u ", start);
    if (sjis_to_utf8(buf + 2, buf + 512, req + n, PATH_MAX_UTF8 + 1) <= 0 || req[n] != '/') return ST_BAD_ARG;
    int r = ask_esp(req, buf, 512, 3000);
    if (r < 5) return ST_NOT_READY;
    if (buf[0] != ST_OK) return buf[0];
    // names to Shift_JIS, in place: [attr][size x4][time x2][date x2][len][name]
    int rd = 5, wr = 5;
    for (int k = 0; k < buf[1]; k++) {
        if (rd + 10 > r) { buf[1] = (uint8_t)k; break; }
        int len = buf[rd + 9]; if (rd + 10 + len > r) { buf[1] = (uint8_t)k; break; }
        memmove(buf + wr, buf + rd, 9); bool lossy = false;
        int m = utf8_to_sjis(buf + rd + 10, len, buf + wr + 10, &lossy);
        buf[wr + 9] = (uint8_t)m; if (lossy) buf[wr] |= 0x80;
        rd += 10 + len; wr += 10 + m;
    }
    memset(buf + wr, 0, 512 - wr);
    return ST_OK;
}
FL static uint8_t do_mount(uint8_t *buf) {
    char req[32 + PATH_MAX_UTF8 + 4]; uint8_t st[4];
    if (job == JOB_BUSY || pend) return ST_BUSY;
    const uint8_t *end = buf + 512; char t[8]; const uint8_t *path = take_target(buf + 1, end, t);
    if (!path) return ST_BAD_ARG;
    int n = snprintf(req, sizeof req, "mount %d %s ", buf[0] == 0xFF ? -1 : buf[0], t);
    if (sjis_to_utf8(path, end, req + n, PATH_MAX_UTF8 + 1) <= 1 || req[n] != '/') return ST_BAD_ARG;
    int r = ask_esp(req, st, sizeof st, 3000);
    if (r < 1) return ST_NOT_READY;
    if (st[0] != ST_OK) return st[0];
    job = JOB_BUSY; job_ms = now_ms(); job_msg[0] = 0;
    return ST_OK;
}
FL static uint8_t do_eject(uint8_t *buf) {
    if (job == JOB_BUSY || pend) return ST_BUSY;
    if (!take_target(buf, buf + 512, pend_target)) return ST_BAD_ARG;
    pend = 1; job = JOB_BUSY; job_ms = now_ms(); job_msg[0] = 0;
    return ST_OK;
}
// Mount points, one per entry: [kind][state][name length][name][path length][path of the image, Shift_JIS]
//   kind 1 floppy drive, 2 hard disk, 3 cartridge slot; state 0 empty, 1 image, 2 the machine's own drive, 3 switched off
FL static int put_target(uint8_t *buf, int o, int kind, int state, const char *name, int shelf) {
    const shelf_ent_t *e = state == 1 ? shelf_get(shelf) : NULL;
    int nl = (int)strlen(name), pl = e ? (int)strnlen(e->path, SHELF_PATH) : 0;
    if (o + 4 + nl + pl > 512) return -1;
    buf[o] = (uint8_t)kind; buf[o + 1] = (uint8_t)state; buf[o + 2] = (uint8_t)nl; memcpy(buf + o + 3, name, nl);
    bool lossy = false; int m = e ? utf8_to_sjis((const uint8_t *)e->path, pl, buf + o + 4 + nl, &lossy) : 0;
    buf[o + 3 + nl] = (uint8_t)m;
    return o + 4 + nl + m;
}
FL static uint8_t do_targets(uint8_t *buf) {
    unsigned start = buf[0], i = 0, cnt = 0; int o = 5; bool more = false;
    memset(buf, 0, 512);
    for (int d = 0; d < FD_UNITS && !more; d++) {
        int kind, state, shelf; if (!fdc_unit_info(d, &kind, &state, &shelf)) continue;
        if (i++ < start) continue;
        int no = put_target(buf, o, kind == VK_HDD ? 2 : 1, state, fdc_unit_name(d), shelf);
        if (no < 0) { more = true; i--; break; }
        o = no; cnt++;
    }
    for (int p = 1; p <= 2 && !more; p++) for (int s = 0; s < 4; s++) {
        bool ex = msx_slot_expanded(p); char name[8]; if (ex) snprintf(name, sizeof name, "%d-%d", p, s); else snprintf(name, sizeof name, "%d", p);
        if (i++ >= start) {
            int shelf = -1; bool set = cart_pending_info(p, s, &shelf, NULL, NULL);
            int no = put_target(buf, o, 3, set ? 1 : 0, name, shelf);
            if (no < 0) { more = true; i--; break; }
            o = no; cnt++;
        }
        if (!ex) break;
    }
    buf[0] = ST_OK; buf[1] = (uint8_t)cnt; buf[2] = more ? 1 : 0; buf[3] = (uint8_t)i; buf[4] = 0;
    return ST_OK;
}

FL uint8_t sdapi_cmd(uint8_t cmd, uint8_t *buf) {
    switch (cmd) {
        case 0x10:   // INFO
            memset(buf, 0, 512); memcpy(buf, "VZSD", 4); buf[4] = API_VERSION; buf[5] = flags(); strncpy((char *)buf + 6, VZ80_VERSION, 16);
            return ST_OK;
        case 0x11: return do_list(buf);
        case 0x12: return do_mount(buf);
        case 0x13: return do_eject(buf);
        case 0x14:   // STATUS
            memset(buf, 0, 512); buf[0] = job; buf[1] = flags(); memcpy(buf + 2, job_msg, sizeof job_msg);
            return ST_OK;
        case 0x15: return do_targets(buf);
        case 0x16: if (job == JOB_BUSY || pend) return ST_BUSY; pend = 2; return ST_OK;   // RESTART
        default: return ST_BAD_CMD;
    }
}
FL void sdapi_job_done(bool ok, const char *msg) {
    if (job != JOB_BUSY) return;
    job = ok ? JOB_OK : JOB_ERR; strncpy(job_msg, msg, sizeof job_msg - 1); job_msg[sizeof job_msg - 1] = 0;
}
FL void sdapi_poll(void) {
    if (pend == 1) {
        pend = 0; int d = fdc_unit_by_name(pend_target), p, s;
        if (d >= 0) { fdc_eject(d); sdapi_job_done(true, "ok"); }
        else if (cart_parse_cell(pend_target, &p, &s)) { cart_eject(p, s); sdapi_job_done(true, "ok restart needed"); }
        else sdapi_job_done(false, "err target");
    } else if (pend == 2) {
        pend = 0; msx_request_start_after_reboot(); sleep_ms(50); crash_mark_planned_reboot(); watchdog_reboot(0, 0, 0);
    }
    if (job == JOB_BUSY && now_ms() - job_ms > 180000) sdapi_job_done(false, "err timeout");
}
