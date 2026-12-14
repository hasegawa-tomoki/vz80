#include "nvs_flash.h"
#include "wifi.h"
#include "sd.h"
#include "cache.h"
#include "sdfw.h"
#include "link.h"
#include "web.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "discovery.h"
#include "esp_ota_ops.h"
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include "esp_core_dump.h"
#include "esp_log.h"
// The previous run's core dump (panic), decoded at boot: a summary line in the ESP log ring (/api/log) and
// /api/status "coredump". The 2.0 board has no console pin, so this is how a panic is read.
char coredump_summary[400];
static void coredump_report(void) {
    if (esp_core_dump_image_check() != ESP_OK) return;
    esp_core_dump_summary_t *s = calloc(1, sizeof *s);
    if (!s) return;
    if (esp_core_dump_get_summary(s) == ESP_OK) {
        int n = snprintf(coredump_summary, sizeof coredump_summary, "task %s pc %08lx mcause %lu mtval %08lx ra %08lx sp %08lx stack:",
                         s->exc_task, (unsigned long)s->exc_pc, (unsigned long)s->ex_info.mcause, (unsigned long)s->ex_info.mtval, (unsigned long)s->ex_info.ra, (unsigned long)s->ex_info.sp);
        const uint32_t *w = (const uint32_t *)s->exc_bt_info.stackdump;
        for (unsigned i = 0; i < s->exc_bt_info.dump_size / 4 && n < (int)sizeof coredump_summary - 10; i++) {
            uint32_t v = w[i];
            if ((v & 0xFF000000u) == 0x42000000u || (v & 0xFF000000u) == 0x40000000u) n += snprintf(coredump_summary + n, sizeof coredump_summary - n, " %08lx", (unsigned long)v);   // code addresses only
        }
        ESP_LOGE("coredump", "%s", coredump_summary);
    }
    free(s);
    esp_core_dump_image_erase();
}

void app_main(void) {
    link_msx_rst_pin_init();   // before anything else: the MSX must not see a reset pulse when the ESP32 restarts
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); nvs_flash_init(); }
    link_init();
    coredump_report();
    sd_init();
    wifi_start();
    web_start();
    disc_start();
    sd_start_monitor();
    cache_start();
    sdfw_start();
    vTaskDelay(pdMS_TO_TICKS(1500));
    link_negotiate();
    // The ESP32 "pending verify" state mirrors the RP2350 trial: once the RP reports slot A (no trial
    // in progress, e.g. after a rollback or a plain restart) this app is confirmed too.
    bool confirmed = false; const char *last_state = "";
    for (;;) {
        for (int i = 0; i < 10; i++) { vTaskDelay(pdMS_TO_TICKS(500)); if (strcmp(wifi_state_str(), last_state)) break; }   // status LED on the RP2350: report changes quickly, otherwise every 5 s
        link_negotiate();   // re-negotiate if the RP rebooted
        { char cmd[32], out[32]; snprintf(cmd, sizeof cmd, "espstate %s", wifi_state_str()); if (link_command(cmd, out, sizeof out, 500) >= 0) last_state = wifi_state_str(); }
        if (!confirmed) { char out[64]; if (link_command("slot", out, sizeof out, 800) > 0 && out[0] == 'A') { esp_ota_mark_app_valid_cancel_rollback(); confirmed = true; } }
    }
}
