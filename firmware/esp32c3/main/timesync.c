// Wall clock from NTP (see timesync.h). lwIP's SNTP client does the polling; this file only feeds it the
// settings from /vz80.cfg and starts it once the network is up (it needs the tcpip thread).
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include "timesync.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_log.h"

#define SYNC_INTERVAL_MS (24u * 60 * 60 * 1000)
static const char *TAG = "time";
static char server[64], tzs[40];      // lwIP keeps the pointer to server[]: only changed while SNTP is stopped
static bool net_up; static unsigned syncs; static int64_t last_sync_us;

static void on_sync(struct timeval *tv) {
    syncs++; last_sync_us = esp_timer_get_time();
    time_t t = tv->tv_sec; struct tm tm; localtime_r(&t, &tm);
    ESP_LOGI(TAG, "synced with %s: %04d-%02d-%02d %02d:%02d:%02d", server, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}
static void restart(void) {
    if (esp_sntp_enabled()) esp_sntp_stop();
    if (!server[0]) return;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, server);
    sntp_set_sync_interval(SYNC_INTERVAL_MS);
    sntp_set_time_sync_notification_cb(on_sync);
    esp_sntp_init();
}
// keep only the characters a host name / TZ string can have (the values also go into JSON)
static void take(char *dst, size_t n, const char *src, const char *extra) {
    size_t o = 0;
    for (; *src && o + 1 < n; src++) {
        unsigned char c = (unsigned char)*src;
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr(extra, c)) dst[o++] = (char)c;
    }
    dst[o] = 0;
}
void timesync_config(const char *srv, const char *tz) {
    char ns[sizeof server], nt[sizeof tzs];
    take(ns, sizeof ns, srv ? srv : TIMESYNC_DEFAULT_NTP, ".-:");
    if (!strcasecmp(ns, "off")) ns[0] = 0;
    take(nt, sizeof nt, tz && tz[0] ? tz : TIMESYNC_DEFAULT_TZ, "+-:,./<>");
    if (strcmp(nt, tzs)) { strcpy(tzs, nt); setenv("TZ", tzs, 1); tzset(); }
    if (!strcmp(ns, server)) return;
    if (esp_sntp_enabled()) esp_sntp_stop();
    strcpy(server, ns);
    ESP_LOGI(TAG, "ntp %s, tz %s", server[0] ? server : "off", tzs);
    if (net_up) restart();
}
void timesync_net_up(void) {
    net_up = true;
    if (syncs && esp_sntp_enabled()) return;      // already running: a Wi-Fi reconnect does not ask again, the daily poll goes on
    restart();
}
size_t timesync_json(char *out, size_t n) {
    char ts[24] = "";
    if (syncs) { time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm); }
    return (size_t)snprintf(out, n, "{\"ntp\":\"%s\",\"tz\":\"%s\",\"synced\":%u,\"age\":%lld,\"time\":\"%s\"}", server, tzs, syncs,
                            syncs ? (long long)((esp_timer_get_time() - last_sync_us) / 1000000) : -1LL, ts);
}
