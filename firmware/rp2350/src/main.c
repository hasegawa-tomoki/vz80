// vz80 RP2350 firmware entry. Phase 0: bus parked, USB console, self-tests.
#include "hardware/structs/nvic.h"
#include "hardware/resets.h"
#include "hardware/irq.h"
#include <stdio.h>
#include "pico/stdlib.h"
#include "pins.h"
#include "hardware/pio.h"
#include "led.h"
#include "psram.h"
#include "console.h"
#include "esp.h"
#include "link.h"
#include "bus.h"
#include "msx.h"
#include "settings.h"
#include "shelf.h"
#include "hdcache.h"
#include "vdpcmd.h"
#include "slot.h"
#include "audio.h"
#include "fm.h"
#include "scc.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "crash.h"
#include "hardware/structs/watchdog.h"

// Disable every 5V-side buffer before anything else, then leave all Z80 signals as
// high-impedance inputs. This holds even if the board is plugged into a live MSX.
static void bus_park(void) {
    gpio_init(PIN_BUS_EN);   gpio_put(PIN_BUS_EN, 1);   gpio_set_dir(PIN_BUS_EN, GPIO_OUT);
    gpio_init(PIN_DATA_OE);  gpio_put(PIN_DATA_OE, 1);  gpio_set_dir(PIN_DATA_OE, GPIO_OUT);
    gpio_init(PIN_DATA_DIR); gpio_put(PIN_DATA_DIR, 0); gpio_set_dir(PIN_DATA_DIR, GPIO_OUT);
    for (uint p = PIN_MA0; p <= PIN_MRFSH; p++) { gpio_init(p); gpio_disable_pulls(p); }
    for (uint p = PIN_NMI; p <= PIN_RESET; p++) { gpio_init(p); gpio_disable_pulls(p); }
    // /HALT and /BUSAK are outputs (through U3): hold them inactive so the MSX never sees a bus grant.
    gpio_put(PIN_MHALT, 1); gpio_set_dir(PIN_MHALT, GPIO_OUT);
    gpio_put(PIN_MBUSAK, 1); gpio_set_dir(PIN_MBUSAK, GPIO_OUT);
    gpio_pull_up(PIN_RESET); gpio_pull_up(PIN_INT);   // inactive when nothing drives them (bench)
}

// Overclock: the requested clock is applied only if the previous attempt booted through (clk_pending
// cleared by the console loop after 10 s); a boot that never got that far falls back to 150 MHz.
static void apply_sys_clock(void) {
    settings_load(); shelf_init();
    uint32_t mhz = settings.sys_mhz;
    if (mhz != 200 && mhz != 250 && mhz != 300) return;
    if (settings.clk_pending) { settings.sys_mhz = 150; settings.clk_pending = 0; settings_save(); return; }
    settings.clk_pending = 1; settings_save();
    vreg_set_voltage(mhz >= 300 ? VREG_VOLTAGE_1_30 : mhz >= 250 ? VREG_VOLTAGE_1_20 : VREG_VOLTAGE_1_15);
    sleep_ms(2);
    set_sys_clock_khz(mhz * 1000, true);
}
void sysclock_confirm(void) {   // called by the console loop once the firmware has been running for a while
    if (settings.clk_pending) { settings.clk_pending = 0; settings_save(); }
}
int main(void) {
    // A trial image (slot B) is entered by a jump from the other slot with PRIMASK set and the other image's
    // interrupt lines still armed. Start like a reset: no NVIC line enabled or pending, interrupts on. Without
    // this every GPIO/DMA/PIO interrupt stayed dead after an OTA until the next power-on (2.0 CS detection
    // never fired, 2026-11-07).
    irq_set_mask_n_enabled(0, ~0u, false); irq_set_mask_n_enabled(1, ~0u, false);
    nvic_hw->icpr[0] = ~0u; nvic_hw->icpr[1] = ~0u;
    __asm volatile("cpsie i" ::: "memory");
    // ... and the peripherals the other image left running: its PIO state machines keep driving pins (a stale
    // audio SM held GPIO45 low under the new one after an OTA) and its DMA channels keep transferring. A
    // power-on reset clears them; do the same here. Harmless on a real reset.
    reset_block_mask(RESETS_RESET_PIO0_BITS | RESETS_RESET_PIO1_BITS | RESETS_RESET_PIO2_BITS | RESETS_RESET_DMA_BITS);
    unreset_block_mask_wait_blocking(RESETS_RESET_PIO0_BITS | RESETS_RESET_PIO1_BITS | RESETS_RESET_PIO2_BITS | RESETS_RESET_DMA_BITS);
    // PIO1's GPIO base must be 16 before ANY program is loaded into it: pio_set_gpio_base() refuses (and bus_init
    // used to ignore the refusal) once a program is in, and with base 0 the pins above 31 wrap (45 -> 13 = A13,
    // 41 -> 9 = A9), the bus data engine lands on A0-A7 and the MSX reads FFh. Root cause of the "audio/LED/SPI
    // init before msx_init breaks the bus" boots of 2026-11-07.
    pio_set_gpio_base(pio1, PIO_DATA_GPIOBASE);
    bus_park();
    apply_sys_clock();
    crash_init();                // read (and clear) a crash record left by the previous run
    stdio_init_all();            // before the slot code: the XIP cache flush there breaks USB stdio if done first
    slot_init();                 // decides A/B; a pending trial is launched later by slot_launch_if_pending()
    esp_init();
    bus_init();
    settings_load();
    link_init();                 // after bus_init: the SPI slave (board 2.0) shares PIO1 with the bus data engine
    msx_init();
    // PSRAM (APS6404L) is reliable up to ~67 MHz here: 150 -> /3 (50), 200 -> /3 (67), 250 -> /4 (62.5)
    unsigned pdiv = (clock_get_hz(clk_sys) + 66999999u) / 67000000u; if (pdiv < 3) pdiv = 3;
    psram_info_t pi = psram_init(pdiv);
    if (!pi.ok) led_set(16, 0, 0);   // PSRAM missing: hold red
    hdcache_init();              // hard disk line cache: scans the far flash tags (table in the PSRAM work area); before fdc_init (msx start)
    vdpcmd_init();               // core 1: VDP command engine on the VRAM shadow
    slot_launch_if_pending();    // trial image in slot B: jump into it now (never returns)
    // 2.0: the audio PWM state machine shares PIO1 with the bus data engine. Started before msx_init() it
    // left the MSX unable to boot (ROM reads all FFh, 2026-11-07, cause not pinned down); started here, after
    // the bus and the PSRAM are up, both run fine (the same init at runtime was always fine).
    // PIO1 state machines other than the bus data engine (the 1.0 LED, the 2.0 audio PWM) start only here, after
    // msx_init() and the PSRAM: started before msx_init() on the 2.0 board they left the bus reading FFh (the Z80
    // looped at 0038h, 2026-11-07; seen with the audio SM and with the LED SM, not understood). Started here, or
    // at run time, both coexist with the bus. led_set() before this point only records the colour.
    led_init();
    if (board_kind() == 2 && audio_init() && settings.tone_hz) audio_tone(settings.tone_hz, 50);   // wiring aid: `set tone HZ`, `save`
    scc_set_gain(settings.scc_vol ? settings.scc_vol : SCC_VOL_DEFAULT);
    fm_init(); fm_set_gain(settings.fm_vol ? settings.fm_vol : FM_VOL_DEFAULT);
    fm_configure(settings.fm, true);   // until the slot scan (msx.c probe_cells) has looked for an MSX-MUSIC ROM: as if the machine had one
    audio_pcm_gain(settings.pcm_vol ? settings.pcm_vol : PCM_VOL_DEFAULT);
    printf("\nvz80 %s\n> ", VZ80_VERSION);
    if (crash_last()[0]) printf("last run ended with: %s\n", crash_last());
    console_run();
}
