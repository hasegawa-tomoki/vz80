#include <stdio.h>
#include <string.h>
#include "fm.h"
#include "audio.h"
#include "third_party/emu2413/emu2413.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"

#define FM_HZ    49716u          // 3579545 / 72: no rate converter inside emu2413
#define RING     2048u           // samples (41 ms)
#define TARGET   1024u           // core 1 keeps this many ahead (20 ms): covers a long VDP command on the same core
#define BATCH    32u             // samples per poll (0.64 ms): the grain of register write timing
#define QN       512u
#define IDLE_N   (FM_HZ * 2u)    // this many zero samples in a row and no write: stop rendering until the next write

static OPLL *chip;
static int16_t ring[RING]; static volatile uint32_t r_wr, r_rd;      // wr: core 1, rd: core 0
static uint16_t q[QN]; static volatile uint32_t q_head, q_tail;      // head: core 0, tail: core 1
static volatile bool emulated, running, seen;
static uint8_t addr; static int gain = 100;
static uint32_t writes, dropped, underruns, batches, zero_run, mode_set; static bool machine_has;
static volatile uint32_t calc_us, calc_batches;   // time spent in OPLL_calc (fm_print_stats)
static uint32_t ph; static int32_t cur; static bool starved = true;

void fm_init(void) { chip = OPLL_new(3579545, FM_HZ); }
void fm_configure(unsigned mode, bool has) {
    mode_set = mode; machine_has = has;
    emulated = chip && audio_ready() && (mode == 2 || (mode == 0 && !has));   // no audio output (board 1.0): the bus keeps the ports
}
void fm_set_mode(unsigned mode) { fm_configure(mode, machine_has); }
bool fm_emulated(void) { return emulated; }
bool fm_machine_has(void) { return machine_has; }
void fm_set_gain(unsigned pct) { gain = pct > 400 ? 400 : (int)pct; }
bool fm_active(void) { return emulated && seen; }

static void push(uint16_t e) {
    uint32_t h = q_head;
    if (h - q_tail >= QN) { dropped++; return; }
    q[h & (QN - 1)] = e; __dmb(); q_head = h + 1;
    running = true; __sev();
}
void fm_reset(void) { addr = 0; seen = false; if (chip) push(0xFF00); }
void fm_io_write(uint8_t port, uint8_t v) {
    if (port == 0x7C) { addr = v & 0x3F; return; }
    writes++; seen = true; push((uint16_t)(addr << 8 | v));
}

bool fm_core1_poll(void) {
    if (!chip || !running) return false;
    while (q_tail != q_head) {
        uint16_t e = q[q_tail & (QN - 1)];
        if (e == 0xFF00) OPLL_reset(chip); else OPLL_writeReg(chip, e >> 8, (uint8_t)e);
        __dmb(); q_tail++; zero_run = 0;
    }
    uint32_t w = r_wr;
    if (w - r_rd >= TARGET) return false;
    uint32_t t0 = time_us_32();
    for (unsigned i = 0; i < BATCH; i++) { int16_t v = OPLL_calc(chip); ring[(w + i) & (RING - 1)] = v; zero_run = v ? 0 : zero_run + 1; }
    calc_us += time_us_32() - t0; calc_batches++;
    __dmb(); r_wr = w + BATCH; batches++;
    if (zero_run >= IDLE_N && q_tail == q_head) running = false;   // silent chip: free the core (a write starts it again)
    return true;
}

// 49716 Hz -> mixer rate (about 44.1 kHz): 1 or 2 chip samples per output sample, averaged.
void fm_render(int32_t *acc, unsigned n, uint32_t rate) {
    if (!emulated || !seen) return;
    uint32_t rd = r_rd, wr = r_wr;
    // After a silence the ring starts empty and core 1 gains on us only slowly (the chip costs 60-80 % of real time):
    // wait for half the target before taking samples again, or the first notes stutter.
    if (starved) { if (wr - rd < TARGET / 2) { __sev(); return; } starved = false; }
    if (rd == wr && !running) starved = true;
    for (unsigned i = 0; i < n; i++) {
        ph += FM_HZ; int32_t sum = 0; int k = 0;
        while (ph >= rate) { ph -= rate; if (rd != wr) { sum += ring[rd++ & (RING - 1)]; k++; } else if (running) underruns++; }
        if (k) cur = sum / k; else if (rd == wr && !running) cur = 0;
        acc[i] += cur * gain / 25;    // x4 at 100 %: one channel is about +-1300 out of emu2413, inaudible next to the PSG as it was (2026-12-08)
    }
    __dmb(); r_rd = rd; __sev();   // core 1 may be asleep waiting for room
}
void fm_print_stats(void) {
    // cost of the chip since the last print (core 1 writes these; a torn read only skews one report)
    uint32_t us = calc_us, nb = calc_batches; calc_us = 0; calc_batches = 0;
    if (nb) printf("fm: cost %lu ns/sample over %lu samples = %lu %% of real time\n", (unsigned long)((uint64_t)us * 1000 / (nb * BATCH)), (unsigned long)(nb * BATCH),
                   (unsigned long)((uint64_t)us * FM_HZ / 10000 / (nb * BATCH)));
    printf("fm: mode %lu machine_has %d emulated %d running %d seen %d writes %lu dropped %lu batches %lu ring %lu underruns %lu gain %d\n", (unsigned long)mode_set, machine_has, emulated, running, seen,
           (unsigned long)writes, (unsigned long)dropped, (unsigned long)batches, (unsigned long)(r_wr - r_rd), (unsigned long)underruns, gain);
}
