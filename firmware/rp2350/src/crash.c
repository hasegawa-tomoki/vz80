#include "crash.h"
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"
#include "hardware/structs/powman.h"

// scratch[0..3]: ours (4..7 belong to the bootrom: watchdog_reboot() overwrites them)
#define CRASH_MAGIC 0xC5A5D00Du
#define PLANNED_MAGIC 0x600DB007u   // a deliberate watchdog reboot (reboot command, firmware update, slot launch)
static char last[96]; static char rst[64];

void crash_init(void) {
    // Why the chip reset last time (POWMAN CHIP_RESET, sticky HAD_* bits): tells a brown-out or RUN-pin reset from a
    // software/watchdog one. The 2026-11-10 unexplained restarts (no crash mark) made this necessary.
    { uint32_t cr = powman_hw->chip_reset; char *o = rst; const char *e = rst + sizeof rst;
      if (cr & POWMAN_CHIP_RESET_HAD_POR_BITS) o += snprintf(o, e - o, "por ");
      if (cr & POWMAN_CHIP_RESET_HAD_BOR_BITS) o += snprintf(o, e - o, "brownout ");
      if (cr & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) o += snprintf(o, e - o, "run-pin ");
      if (cr & POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS) o += snprintf(o, e - o, "debugger ");
      if (cr & POWMAN_CHIP_RESET_HAD_RESCUE_BITS) o += snprintf(o, e - o, "rescue ");
      if (cr & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS) o += snprintf(o, e - o, "glitch ");
      if (cr & POWMAN_CHIP_RESET_HAD_HZD_SYS_RESET_REQ_BITS) o += snprintf(o, e - o, "sysreset ");
      if (cr & (POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_SWCORE_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_ASYNC_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_RSM_BITS)) o += snprintf(o, e - o, "watchdog ");
      if (cr & POWMAN_CHIP_RESET_HAD_SWCORE_PD_BITS) o += snprintf(o, e - o, "swcore-pd ");
      if (o > rst) o[-1] = 0; else snprintf(rst, sizeof rst, "%08lx", (unsigned long)cr);
      powman_hw->chip_reset = 0x5afe0000u | (cr & 0x1fff0000u); }   // the HAD_* bits are sticky (write 1 to clear): next time show only the next reset's cause
    if (watchdog_hw->scratch[0] == CRASH_MAGIC) {
        snprintf(last, sizeof last, "hardfault pc=%08lx lr=%08lx at %lu ms", (unsigned long)watchdog_hw->scratch[1], (unsigned long)watchdog_hw->scratch[2], (unsigned long)watchdog_hw->scratch[3]);
        watchdog_hw->scratch[0] = 0;
    } else if (watchdog_hw->scratch[0] == PLANNED_MAGIC) {
        watchdog_hw->scratch[0] = 0;
    } else if (watchdog_caused_reboot()) {
        // scratch[1] = the last crash_mark() before the hang (console loop stage, SPI interrupt...)
        snprintf(last, sizeof last, "watchdog reboot (hang) at mark %lu", (unsigned long)watchdog_hw->scratch[1]);
    }
}
void crash_mark_planned_reboot(void) { watchdog_hw->scratch[0] = PLANNED_MAGIC; }
void crash_mark(uint32_t m) { watchdog_hw->scratch[1] = m; }
const char *crash_last(void) { return last; }
const char *crash_reset_reason(void) { return rst; }

void __attribute__((used)) hardfault_c(uint32_t *sp) {
    watchdog_hw->scratch[0] = CRASH_MAGIC;
    watchdog_hw->scratch[1] = sp[6];   // stacked PC
    watchdog_hw->scratch[2] = sp[5];   // stacked LR
    watchdog_hw->scratch[3] = to_ms_since_boot(get_absolute_time());
    watchdog_reboot(0, 0, 10);
    for (;;) tight_loop_contents();
}
void __attribute__((naked)) isr_hardfault(void) {
    __asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b hardfault_c");
}
