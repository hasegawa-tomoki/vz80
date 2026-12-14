// Wi-Fi manager: STA with stored credentials, SoftAP fallback (also started if STA has no IP after 20 s).
#include <string.h>
#include <stdio.h>
#include "wifi.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_private/wifi.h"   // esp_wifi_internal_set_fix_rate (11b experiment)
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_core_dump.h"
#include <stdlib.h>
#include "sd.h"
#include "timesync.h"

#define AP_PASS "vz80setup"

static char ssid[33], pass[65], ap_ssid[16], dispname[32], macstr[18];
static uint32_t ip_u32;
static bool have_creds, sta_ip, ap_up;
static char ip_str[16] = "0.0.0.0";
static int retries, last_reason;
#define TXPOWER_MIN 8                          // stored/accepted floor: below this a weak AP is out of reach (2 dBm cut the board off, 2026-11-08)
static bool started; static int8_t txpower_dbm;   // 0 = chip default (20 dBm). Lower it when the MSX's 5 V cannot take the transmit peaks (display drop-outs)
static esp_timer_handle_t fallback_timer;

static void load_creds(void) {
    nvs_handle_t h;
    if (nvs_open("vz80", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof ssid; if (nvs_get_str(h, "ssid", ssid, &n) != ESP_OK) ssid[0] = 0;
    n = sizeof pass; if (nvs_get_str(h, "pass", pass, &n) != ESP_OK) pass[0] = 0;
    n = sizeof dispname; if (nvs_get_str(h, "name", dispname, &n) != ESP_OK) dispname[0] = 0;
    if (nvs_get_i8(h, "txpower", &txpower_dbm) != ESP_OK || txpower_dbm < TXPOWER_MIN) txpower_dbm = 0;   // below the floor the link is useless at a weak AP: default
    nvs_close(h);
    have_creds = ssid[0] != 0;
}
// Transmit power. Lowering it is the cure for 5 V sag on transmit peaks, but 2 dBm at a -92 dBm AP cut the board off until a
// USB flash (2026-11-08). Hence: a floor of TXPOWER_MIN, and the HTTP path is a trial: the new value is applied and stored only
// after another HTTP request arrives within TXPOWER_TRIAL_S (proof the link still works); otherwise the old value comes back.
#define TXPOWER_TRIAL_S 60
static int8_t txpower_prev; static bool txpower_trial; static esp_timer_handle_t txpower_timer;
static void apply_tx_power(void) { esp_wifi_set_max_tx_power((int8_t)((txpower_dbm >= TXPOWER_MIN && txpower_dbm <= 20 ? txpower_dbm : 20) * 4)); }
static void save_tx_power(void) { nvs_handle_t h; if (nvs_open("vz80", NVS_READWRITE, &h) == ESP_OK) { if (txpower_dbm) nvs_set_i8(h, "txpower", txpower_dbm); else nvs_erase_key(h, "txpower"); nvs_commit(h); nvs_close(h); } }
static void on_txpower_timeout(void *arg) { if (!txpower_trial) return; txpower_trial = false; txpower_dbm = txpower_prev; if (started) apply_tx_power(); ESP_LOGW("wifi", "txpower trial not confirmed: back to %d dBm", txpower_dbm ? txpower_dbm : 20); }
bool wifi_set_tx_power_trial(int dbm) {
    if (dbm < TXPOWER_MIN || dbm > 20) return false;
    if (!txpower_trial) txpower_prev = txpower_dbm;
    txpower_dbm = (int8_t)dbm; if (started) apply_tx_power();
    if (!txpower_timer) { const esp_timer_create_args_t a = { .callback = on_txpower_timeout, .name = "txpower" }; esp_timer_create(&a, &txpower_timer); }
    esp_timer_stop(txpower_timer); esp_timer_start_once(txpower_timer, (uint64_t)TXPOWER_TRIAL_S * 1000000);
    txpower_trial = true; return true;
}
void wifi_tx_power_confirm(void) { if (!txpower_trial) return; txpower_trial = false; if (txpower_timer) esp_timer_stop(txpower_timer); save_tx_power(); ESP_LOGI("wifi", "txpower %d dBm confirmed", txpower_dbm ? txpower_dbm : 20); }

// 11b experiment (2026-11-09): at a weak AP the link falls to 802.11b at 1 Mbps, where one 1500-byte frame keeps the PA on for
// 12 ms. Three A10/A11 faults happened only at such an AP; at a strong AP nothing reproduces. This recreates the long-frame
// transmit state without moving the board: 1 = 11b only (rate adaptation among 1..11 Mbps), 2 = 11b fixed at 1 Mbps (long
// preamble; the fix-rate call is refused when TX AMPDU is compiled in, so rc is reported). Volatile: never stored, and a
// dead-man timer puts b/g/n back PROTO_DEADMAN_S after the last HTTP request, so a board that becomes unreachable heals itself.
#define PROTO_DEADMAN_S 120
static int proto_mode; static esp_err_t proto_rate_rc; static esp_timer_handle_t proto_timer;
// modes: 0 b/g/n, 1 11b adaptive, 2..5 11b fixed at 1 / 2 / 5.5 / 11 Mbps (long preamble)
static const wifi_phy_rate_t proto_fixed_rate[] = { WIFI_PHY_RATE_1M_L, WIFI_PHY_RATE_1M_L, WIFI_PHY_RATE_1M_L, WIFI_PHY_RATE_2M_L, WIFI_PHY_RATE_5M_L, WIFI_PHY_RATE_11M_L };
static void apply_proto(void) {
    esp_wifi_set_protocol(WIFI_IF_STA, proto_mode ? WIFI_PROTOCOL_11B : (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N));
    proto_rate_rc = esp_wifi_internal_set_fix_rate(WIFI_IF_STA, proto_mode >= 2, proto_fixed_rate[proto_mode]);
}
static void on_proto_timeout(void *arg) { if (!proto_mode) return; proto_mode = 0; apply_proto(); ESP_LOGW("wifi", "11b experiment: no request for %d s, back to b/g/n", PROTO_DEADMAN_S); }
void wifi_proto_touch(void) {
    if (!proto_mode) return;
    if (!proto_timer) { const esp_timer_create_args_t a = { .callback = on_proto_timeout, .name = "proto" }; esp_timer_create(&a, &proto_timer); }
    esp_timer_stop(proto_timer); esp_timer_start_once(proto_timer, (uint64_t)PROTO_DEADMAN_S * 1000000);
}
bool wifi_set_proto(int mode) {
    if (mode < 0 || mode > 5 || !started) return false;
    proto_mode = mode; apply_proto(); wifi_proto_touch();
    if (!mode && proto_timer) esp_timer_stop(proto_timer);
    ESP_LOGW("wifi", "protocol mode %d (fix-rate rc %d)", mode, (int)proto_rate_rc);
    return true;
}
int wifi_proto(void) { return proto_mode; }
int wifi_proto_rate_rc(void) { return (int)proto_rate_rc; }
int wifi_rssi(void) { wifi_ap_record_t ap; if (!sta_ip || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return 0; return ap.rssi; }
int wifi_tx_power(void) { int8_t q = 0; if (esp_wifi_get_max_tx_power(&q) != ESP_OK) return 0; return q / 4; }
bool wifi_set_tx_power(int dbm) {   // unconditional (RP console / USB recovery path); 0 = default
    if (dbm != 0 && (dbm < TXPOWER_MIN || dbm > 20)) return false;
    txpower_trial = false; if (txpower_timer) esp_timer_stop(txpower_timer);
    txpower_dbm = (int8_t)dbm; if (started) apply_tx_power(); save_tx_power();
    return true;
}

static void start_ap(void) {
    if (ap_up) return;
    wifi_config_t ap = {0};
    strncpy((char *)ap.ap.ssid, ap_ssid, sizeof ap.ap.ssid);
    strncpy((char *)ap.ap.password, AP_PASS, sizeof ap.ap.password);
    ap.ap.ssid_len = strlen(ap_ssid); ap.ap.channel = 1; ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_mode_t m; esp_wifi_get_mode(&m);
    esp_wifi_set_mode(m == WIFI_MODE_STA ? WIFI_MODE_APSTA : WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    ap_up = true;
}

static void on_fallback(void *arg) { if (!sta_ip) start_ap(); }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        last_reason = d->reason; sta_ip = false; ip_u32 = 0; strcpy(ip_str, "0.0.0.0"); retries++;
        esp_wifi_connect();   // keep trying forever; the AP fallback covers reachability meanwhile
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(ip_str, sizeof ip_str, IPSTR, IP2STR(&e->ip_info.ip));
        ip_u32 = e->ip_info.ip.addr; sta_ip = true;
        timesync_net_up();
    }
}

static void save_creds(const char *s, const char *p) {
    nvs_handle_t h;
    if (nvs_open("vz80", NVS_READWRITE, &h) == ESP_OK) {
        if (s && s[0]) { nvs_set_str(h, "ssid", s); nvs_set_str(h, "pass", p ? p : ""); }
        else { nvs_erase_key(h, "ssid"); nvs_erase_key(h, "pass"); }
        nvs_commit(h); nvs_close(h);
    }
}
// /vz80.cfg on the card wins over what NVS holds (the card is the thing the user edits).
static void take_sd_cfg(void) {
    const char *s, *p, *nm;
    if (!sd_cfg(&s, &p, &nm)) return;
    if (strcmp(s, ssid) || strcmp(p, pass)) { strncpy(ssid, s, sizeof ssid - 1); strncpy(pass, p, sizeof pass - 1); save_creds(ssid, pass); }
    have_creds = true;
    if (nm[0] && strcmp(nm, dispname)) wifi_set_name(nm);
}
void wifi_apply_cfg(const char *s, const char *p, const char *nm) {
    if (!s || !s[0]) return;
    bool changed = strcmp(s, ssid) || strcmp(p ? p : "", pass);
    if (nm && nm[0] && strcmp(nm, dispname)) wifi_set_name(nm);
    if (!changed) return;
    strncpy(ssid, s, sizeof ssid - 1); strncpy(pass, p ? p : "", sizeof pass - 1); have_creds = true;
    save_creds(ssid, pass);
    if (!started) return;
    wifi_config_t sc = {0};
    strncpy((char *)sc.sta.ssid, ssid, sizeof sc.sta.ssid);
    strncpy((char *)sc.sta.password, pass, sizeof sc.sta.password);
    sc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wifi_mode_t m; esp_wifi_get_mode(&m);
    if (m == WIFI_MODE_AP) esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_STA, &sc);
    esp_wifi_disconnect(); esp_wifi_connect();
}
void wifi_start(void) {
    load_creds();
    take_sd_cfg();
    uint8_t mac[6]; esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ap_ssid, sizeof ap_ssid, "vz80-%02X%02X", mac[4], mac[5]);
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(macstr, sizeof macstr, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    esp_netif_init(); esp_event_loop_create_default();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta(); esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(sta, "vz80");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (have_creds) {
        wifi_config_t sc = {0};
        strncpy((char *)sc.sta.ssid, ssid, sizeof sc.sta.ssid);
        strncpy((char *)sc.sta.password, pass, sizeof sc.sta.password);
        sc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        esp_wifi_set_mode(WIFI_MODE_STA);
        esp_wifi_set_config(WIFI_IF_STA, &sc);
        const esp_timer_create_args_t ta = { .callback = on_fallback, .name = "apfb" };
        esp_timer_create(&ta, &fallback_timer);
        esp_timer_start_once(fallback_timer, 20 * 1000000);
    } else {
        esp_wifi_set_mode(WIFI_MODE_AP);
        start_ap();
    }
    esp_wifi_start();
    esp_wifi_set_ps(WIFI_PS_NONE);
    apply_tx_power();
    started = true;
}

void wifi_status(char *out, size_t n) {
    snprintf(out, n, "esp fw=%s mode=%s%s ssid=%s ip=%s ap=%s retries=%d reason=%d heap=%lu",
             VZ80_VERSION, have_creds ? "sta" : "", ap_up ? "ap" : "", have_creds ? ssid : "-", ip_str,
             ap_up ? ap_ssid : "-", retries, last_reason, (unsigned long)esp_get_free_heap_size());
}

// nvs_erase_key, and nvs_set_str over an older value, only mark the old entry as erased: its bytes (the password) stay
// readable in the flash (found 2026-12-16 by reading the partition after `wifi clear`). So erase the whole NVS partition
// and write back what is kept; all = keep nothing (shipclear). The core dump partition goes too: a dump holds this RAM.
// The caller restarts the ESP32 afterwards (handles of other tasks are invalid, the PHY calibration data is gone).
void wifi_scrub(bool all) {
    struct { char key[NVS_KEY_NAME_MAX_SIZE]; int8_t i8; char *str; } kept[8]; int n = 0;
    nvs_handle_t h;
    if (!all && nvs_open("vz80", NVS_READONLY, &h) == ESP_OK) {
        nvs_iterator_t it = NULL;
        for (esp_err_t e = nvs_entry_find("nvs", "vz80", NVS_TYPE_ANY, &it); e == ESP_OK && n < 8; e = nvs_entry_next(&it)) {
            nvs_entry_info_t inf; nvs_entry_info(it, &inf);
            strlcpy(kept[n].key, inf.key, sizeof kept[n].key); kept[n].str = NULL;
            if (inf.type == NVS_TYPE_STR) {
                size_t len = 0;
                if (nvs_get_str(h, inf.key, NULL, &len) != ESP_OK || !(kept[n].str = malloc(len))) continue;
                if (nvs_get_str(h, inf.key, kept[n].str, &len) != ESP_OK) { free(kept[n].str); continue; }
                n++;
            } else if (inf.type == NVS_TYPE_I8 && nvs_get_i8(h, inf.key, &kept[n].i8) == ESP_OK) n++;
        }
        nvs_release_iterator(it); nvs_close(h);
    }
    nvs_flash_deinit(); nvs_flash_erase(); nvs_flash_init();
    if (n && nvs_open("vz80", NVS_READWRITE, &h) == ESP_OK) {
        for (int i = 0; i < n; i++) { if (kept[i].str) nvs_set_str(h, kept[i].key, kept[i].str); else nvs_set_i8(h, kept[i].key, kept[i].i8); }
        nvs_commit(h); nvs_close(h);
    }
    for (int i = 0; i < n; i++) free(kept[i].str);
    esp_core_dump_image_erase();
}
void wifi_set_credentials(const char *s, const char *p) { save_creds(s, p); wifi_scrub(false); }

uint32_t wifi_ip4(void) { return sta_ip ? ip_u32 : 0; }
const char *wifi_mac_str(void) { return macstr; }
const char *wifi_state_str(void) { return sta_ip ? "up" : have_creds ? "joining" : "unset"; }
const char *wifi_ssid(void) { return have_creds ? ssid : ""; }
const char *wifi_pass(void) { return have_creds ? pass : ""; }
const char *wifi_name(void) { return dispname; }
void wifi_set_name(const char *name) {
    nvs_handle_t h;
    strncpy(dispname, name ? name : "", sizeof dispname - 1); dispname[sizeof dispname - 1] = 0;
    if (nvs_open("vz80", NVS_READWRITE, &h) == ESP_OK) { nvs_set_str(h, "name", dispname); nvs_commit(h); nvs_close(h); }
}
