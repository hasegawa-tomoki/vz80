#pragma once
#include <stddef.h>
#include <stdbool.h>
void wifi_start(void);
// One-line status: "esp fw=.. mode=.. ssid=.. ip=.. ap=.. retries=.. reason=.."
void wifi_status(char *out, size_t n);
// Store credentials (empty ssid clears) and restart.
void wifi_set_credentials(const char *ssid, const char *pass);   // NULL ssid = clear; scrubs the old value out of the flash
void wifi_scrub(bool all);   // erase the NVS partition and the core dump; all = keep nothing. Restart afterwards
uint32_t wifi_ip4(void);               // network byte order, 0 if no STA address
const char *wifi_mac_str(void);        // "aa:bb:cc:dd:ee:ff"
const char *wifi_state_str(void);      // "up" / "joining" / "unset" (vhd68 vocabulary)
const char *wifi_ssid(void);
const char *wifi_pass(void);           // stored password (only for writing the card's vz80.cfg)
const char *wifi_name(void);           // display name from NVS ("" if unset)
void wifi_set_name(const char *name);
// Settings from the SD card's /vz80.cfg: stored to NVS and, when Wi-Fi is already running, applied live.
void wifi_apply_cfg(const char *ssid, const char *pass, const char *name);
int wifi_tx_power(void);                 // current maximum transmit power, dBm
int wifi_rssi(void);                     // RSSI of the joined AP in dBm, 0 when not joined
bool wifi_set_tx_power(int dbm);         // 0 = default, else 8..20 dBm; applied and stored at once (console / recovery)
bool wifi_set_tx_power_trial(int dbm);   // HTTP path: applied now, stored only once another HTTP request confirms within 60 s
void wifi_tx_power_confirm(void);        // any HTTP request        // 2..20 dBm, applied now and kept in NVS (vz80.cfg txpower= also sets it)
// 11b experiment (volatile, see wifi.c): 0 = b/g/n, 1 = 11b only, 2..5 = 11b fixed at 1/2/5.5/11 Mbps. Reverts PROTO_DEADMAN_S after the last HTTP request.
bool wifi_set_proto(int mode);
int wifi_proto(void);
int wifi_proto_rate_rc(void);            // esp_err_t of the last fix-rate call (0 = applied)
void wifi_proto_touch(void);             // any HTTP request: restarts the dead-man timer
