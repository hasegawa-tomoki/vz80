#pragma once
#include <stddef.h>
// Wall clock from NTP: once when the station gets an address, then once a day. FatFs stamps files with it
// (without it every file written through the Web UI is dated 1980-01-01).
// /vz80.cfg: "ntp=HOST" (default TIMESYNC_DEFAULT_NTP, "ntp=off" disables), "tz=POSIX TZ" (default TIMESYNC_DEFAULT_TZ).
#define TIMESYNC_DEFAULT_NTP "ntp.nict.jp"
#define TIMESYNC_DEFAULT_TZ  "JST-9"
void timesync_config(const char *server, const char *tz);   // NULL = default; "" or "off" = no NTP
void timesync_net_up(void);                                 // the station got an address
size_t timesync_json(char *out, size_t n);                  // {"ntp":"..","tz":"..","synced":N,"age":SECONDS,"time":"YYYY-MM-DD HH:MM:SS"}
