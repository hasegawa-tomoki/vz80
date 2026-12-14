// Board 2.0 audio output: PIO PWM on GPIO45 fed by DMA from a sample buffer in the PSRAM work area.
// Test tone only for now (see audio.h).
#include <math.h>
#include <string.h>
#include <stdio.h>
#include "audio.h"
#include "pins.h"
#include "psram.h"
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "pwm.pio.h"
#include "scc.h"
#include "fm.h"
#include "hardware/dma.h"

#define RATE_HZ 44100u
#define N_SAMPLES 1024u                        // ring: the DMA read address wraps at 4 KiB (1024 x uint32)
#define RING_BITS 12
// The ring lives in SRAM on purpose. It used to sit in PSRAM: every far-flash (HDD) read and flash write leaves XIP for a
// moment, the DMA read from the PSRAM window then fails with a bus error and the channel halts for good = silence until
// the next audio_tone/reboot (seen twice on board 2.0 #1, 2026-11-07/08).
static uint32_t buf[N_SAMPLES] __attribute__((aligned(1u << RING_BITS)));
static PIO pio; static int sm = -1, dma = -1; static uint off; static uint32_t period; static bool ready, running, streaming;
static uint32_t fill_pos, fills, underruns, restarts, rendered; static uint8_t pcm_val = 0x80; static uint32_t pcm_last_us; static bool pcm_seen;

static const char *fail_reason = "not tried";
const char *audio_init_reason(void) { return ready ? "ok" : fail_reason; }
bool audio_init(void) {
    if (ready) return true;
    pio = pio1;
    if (pio_get_gpio_base(pio) != PIO_DATA_GPIOBASE && pio_set_gpio_base(pio, PIO_DATA_GPIOBASE) != PICO_OK) { fail_reason = "PIO1 gpio base is not 16"; return false; }   // never let GPIO45 wrap to 13 (A13)
    if (!pio_can_add_program(pio, &pwm_program)) { fail_reason = "no PIO1 program space"; return false; }
    sm = pio_claim_unused_sm(pio, false); if (sm < 0) { fail_reason = "no PIO1 state machine"; return false; }
    off = pio_add_program(pio, &pwm_program);
    // pwm.pio: 3 instructions per period head + (period + 1) counts x 3 cycles (jmp x!=y / jmp skip|nop / jmp y--) =
    // 3 * period + 6 sys cycles per sample. The old "two cycles per count" gave 29377 Hz for a 44100 setting (measured
    // with the rendered-sample counter, 2026-11-10): SCC a fifth low and the turboR PCM queue overflowing.
    period = (clock_get_hz(clk_sys) / RATE_HZ - 6) / 3;
    pio_gpio_init(pio, PIN_AUDIO_PWM);
    pio_sm_set_consecutive_pindirs(pio, (uint)sm, PIN_AUDIO_PWM, 1, true);
    pio_sm_config c = pwm_program_get_default_config(off);
    sm_config_set_sideset_pins(&c, PIN_AUDIO_PWM);
    pio_sm_init(pio, (uint)sm, off, &c);
    pio_sm_put_blocking(pio, (uint)sm, period);
    pio_sm_exec(pio, (uint)sm, pio_encode_pull(false, false));
    pio_sm_exec(pio, (uint)sm, pio_encode_out(pio_isr, 32));
    pio_sm_put_blocking(pio, (uint)sm, period / 2);                  // idle at mid level (the coupling capacitor sits at the DC point)
    pio_sm_set_enabled(pio, (uint)sm, true);
    dma = dma_claim_unused_channel(false);
    if (dma < 0) {   // give the PIO back, or the next attempt fails with "no program space" for good
        pio_sm_set_enabled(pio, (uint)sm, false); pio_remove_program(pio, &pwm_program, off); pio_sm_unclaim(pio, (uint)sm); sm = -1;
        fail_reason = "no DMA channel"; return false;
    }
    ready = true;
    return true;
}
bool audio_ready(void) { return ready; }
uint32_t audio_rate_hz(void) { return ready ? clock_get_hz(clk_sys) / (period * 3 + 6) : 0; }

void audio_off(void) {
    if (!running) return;
    dma_channel_abort(dma); running = false; streaming = false;
    pio_sm_put_blocking(pio, (uint)sm, period / 2);
}
void audio_stream_off(void) { audio_off(); }
static void dma_start(void) {
    dma_channel_config c = dma_channel_get_default_config(dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, RING_BITS);                   // read address wraps at the ring size
    channel_config_set_dreq(&c, pio_get_dreq(pio, (uint)sm, true));
    dma_channel_configure(dma, &c, &pio->txf[sm], buf, 0x0FFFFFFF, true);
    running = true;
}
// ---- streaming mixer ---------------------------------------------------------------------------------
#define LEAD 700u                             // samples kept ahead of the DMA (about 16 ms at 44.1 kHz)
#define CHUNK 128u
static inline uint32_t dma_pos(void) { return (uint32_t)((dma_channel_hw_addr(dma)->read_addr - (uintptr_t)buf) / 4) & (N_SAMPLES - 1); }
// turboR PCM: the program writes one sample per 1/15750 s (paced by the A4h counter). Queue them (PSRAM ring, 2 KB =
// 130 ms) and resample to the mixer rate in render(); before 2026-11-10 only the latest byte was taken once per fill,
// which cannot reproduce speech.
#define PCM_RING 2048u
static int pcm_gain = 100;
void audio_pcm_gain(unsigned pct) { pcm_gain = pct > 400 ? 400 : (int)pct; }
static uint8_t *const pcm_ring = (uint8_t *)PSRAM_WORK_PCM; static uint32_t pcm_wr, pcm_rd, pcm_in, pcm_out, pcm_drop, pcm_phase; static uint8_t pcm_cur = 0x80;
void audio_pcm_set(uint8_t v) {
    pcm_val = v; pcm_last_us = time_us_32(); pcm_seen = true;
    if (pcm_wr - pcm_rd >= PCM_RING) { pcm_rd = pcm_wr - PCM_RING / 2; pcm_drop++; }   // mixer fell behind: keep the newest half
    pcm_ring[pcm_wr++ & (PCM_RING - 1)] = v; pcm_in++;
}
uint32_t audio_rendered(void) { return rendered; }
void audio_pcm_stats(uint32_t *in, uint32_t *out, uint32_t *drop, uint32_t *queued) { if (in) *in = pcm_in; if (out) *out = pcm_out; if (drop) *drop = pcm_drop; if (queued) *queued = pcm_wr - pcm_rd; }
void audio_stats(uint32_t *f, uint32_t *u, bool *s) { if (f) *f = fills; if (u) *u = underruns; if (s) *s = streaming; }
uint32_t audio_restarts(void) { return restarts; }
void audio_diag(void) {   // bring-up: is the PWM state machine still running and the DMA still feeding it?
    if (!ready) { printf("audio diag: not ready\n"); return; }
    dma_channel_hw_t *h = dma_channel_hw_addr(dma);
    printf("audio diag: pio sm=%d enabled=%u pc=%u off=%u txlevel=%u stalled=%u | dma ch=%d busy=%u count=%lu pos=%lu ctrl=%08lx restarts=%lu | ring[0..3]=%lu %lu %lu %lu mid=%lu fill_pos=%lu\n",
           sm, (unsigned)((pio->ctrl >> sm) & 1), pio_sm_get_pc(pio, (uint)sm), off, (unsigned)pio_sm_get_tx_fifo_level(pio, (uint)sm), (unsigned)((pio->fdebug >> (24 + sm)) & 1),
           dma, (unsigned)((h->ctrl_trig >> 26) & 1), (unsigned long)h->transfer_count, (unsigned long)dma_pos(), (unsigned long)h->ctrl_trig, (unsigned long)restarts,
           (unsigned long)buf[0], (unsigned long)buf[1], (unsigned long)buf[2], (unsigned long)buf[3], (unsigned long)(period / 2), (unsigned long)fill_pos);
}
static void render(uint32_t at, unsigned n) {
    static int32_t acc[CHUNK];
    memset(acc, 0, n * sizeof acc[0]);
    scc_render(acc, n, audio_rate_hz());
    fm_render(acc, n, audio_rate_hz());
    if (pcm_seen && (uint32_t)(time_us_32() - pcm_last_us) < 200000u) {
        // 15750 Hz samples -> mixer rate: advance the queue by 15750/rate per output sample (zero-order hold)
        uint32_t rate = audio_rate_hz();
        for (unsigned i = 0; i < n; i++) {
            pcm_phase += 15750u;
            while (pcm_phase >= rate) { pcm_phase -= rate; if (pcm_wr != pcm_rd) { pcm_cur = pcm_ring[pcm_rd++ & (PCM_RING - 1)]; pcm_out++; } }
            acc[i] += (((int32_t)pcm_cur - 128) << 7) * pcm_gain / 100;   // +-16384 at 100 %; the final clamp catches the rest
        }
    } else pcm_cur = 0x80;
    uint32_t mid = period / 2;
    for (unsigned i = 0; i < n; i++) {
        int32_t v = acc[i]; if (v > 32767) v = 32767; if (v < -32768) v = -32768;
        buf[(at + i) & (N_SAMPLES - 1)] = (uint32_t)((int32_t)mid + ((v * (int32_t)(mid - 1)) >> 15));
    }
}
void audio_poll(void) {
    if (!ready) return;
    if (!streaming) {
        if (!scc_active() && !pcm_seen && !fm_active()) return;
        audio_off();
        for (uint32_t i = 0; i < N_SAMPLES; i++) buf[i] = period / 2;
        dma_start(); streaming = true; fill_pos = (dma_pos() + 64) & (N_SAMPLES - 1);
    }
    dma_channel_hw_t *h = dma_channel_hw_addr(dma);
    if ((h->ctrl_trig & DMA_CH0_CTRL_TRIG_AHB_ERROR_BITS) || !(h->ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS)) {   // bus error or stopped: the channel halts for good, restart it
        restarts++;
        h->al1_ctrl = h->al1_ctrl | DMA_CH0_CTRL_TRIG_READ_ERROR_BITS | DMA_CH0_CTRL_TRIG_WRITE_ERROR_BITS;   // write-1-to-clear
        dma_channel_abort(dma); dma_start(); fill_pos = (dma_pos() + 64) & (N_SAMPLES - 1);
    }
    uint32_t cur = dma_pos();
    uint32_t ahead = (fill_pos - cur) & (N_SAMPLES - 1);
    if (ahead > LEAD) { underruns++; fill_pos = (cur + 64) & (N_SAMPLES - 1); ahead = 64; }   // more than we ever fill = the DMA passed us: resync (N - LEAD must stay > 0)
    while (ahead < LEAD) {
        unsigned n = LEAD - ahead; if (n > CHUNK) n = CHUNK;
        render(fill_pos, n); fill_pos = (fill_pos + n) & (N_SAMPLES - 1); ahead += n; fills++; rendered += n;
    }
}
void audio_tone(uint32_t hz, uint32_t level) {
    if (!ready) return;
    audio_off();
    if (!hz) return;
    if (level > 100) level = 100;
    uint32_t rate = audio_rate_hz();
    uint32_t k = (hz * N_SAMPLES + rate / 2) / rate; if (!k) k = 1;   // whole periods per ring so the wrap is seamless
    double amp = (period / 2.0 - 1) * level / 100.0;
    for (uint32_t i = 0; i < N_SAMPLES; i++) buf[i] = (uint32_t)(period / 2.0 + amp * sin(2 * M_PI * k * i / N_SAMPLES));
    dma_start();
}
