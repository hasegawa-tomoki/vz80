// Konami SCC synthesis (see scc.h). Timing: a channel steps through its 32-byte waveform once every
// 32 x (period + 1) cycles of 3.579545 MHz, i.e. f = 3579545 / (32 (period + 1)) Hz. Rendering uses a
// 16.16 phase accumulator per channel at the PWM sample rate; register writes land at the next fill
// (a few milliseconds), which is fine for music.
#include <string.h>
#include "scc.h"

#define SCC_CLK 3579545u
static uint8_t mem[256], memp[256];                  // register images: SCC layout (9800h) and SCC+ layout (B800h)
static bool plus_mode;                                // SCC+ mode (BFFEh bit 5): channel 5 has its own waveform
static int8_t wave[5][32];
static uint16_t period[5]; static uint8_t vol[5], enable;
static uint32_t phase[5], inc[5];
static uint32_t writes; static bool active; static uint32_t last_rate; static int gain_pct = 100;
void scc_set_gain(unsigned pct) { gain_pct = pct > 400 ? 400 : (int)pct; }

static void set_inc(int ch, uint32_t rate) {
    uint32_t p = period[ch];
    inc[ch] = (uint32_t)((((uint64_t)SCC_CLK) << 16) / ((uint64_t)(p + 1) * (rate ? rate : 44100u)));
}
void scc_reset(void) {
    memset(mem, 0, sizeof mem); memset(memp, 0, sizeof memp); plus_mode = false; memset(wave, 0, sizeof wave); memset(period, 0, sizeof period); memset(vol, 0, sizeof vol);
    memset(phase, 0, sizeof phase); enable = 0; active = false;
    for (int ch = 0; ch < 5; ch++) set_inc(ch, last_rate ? last_rate : 44100u);
}
void scc_write(uint8_t reg, uint8_t v) {
    writes++; active = true;
    if (reg < 0x80) {                                   // waveforms; 60h-7Fh is shared by channels 4 and 5
        mem[reg] = v;
        int ch = reg >> 5; wave[ch][reg & 31] = (int8_t)v;
        if (ch == 3 && !plus_mode) wave[4][reg & 31] = (int8_t)v;
        return;
    }
    if (reg >= 0xE0) { mem[reg] = v; return; }         // test register: deformation modes not emulated
    reg = (uint8_t)(0x80 | (reg & 0x1F));               // 80h-9Fh, mirrored at A0h-DFh
    mem[reg] = v;
    if (reg < 0x8A) {
        int ch = (reg - 0x80) >> 1;
        if (reg & 1) period[ch] = (uint16_t)((period[ch] & 0x0FF) | ((v & 0x0F) << 8)); else period[ch] = (uint16_t)((period[ch] & 0xF00) | v);
        set_inc(ch, last_rate); phase[ch] = 0;          // the real chip restarts the counter on a frequency write
    } else if (reg < 0x8F) vol[reg - 0x8A] = (uint8_t)(v & 0x0F);
    else if (reg == 0x8F) enable = (uint8_t)(v & 0x1F);
}
const uint8_t *scc_mem(void) { return mem; }
// SCC+ (SCC-I) layout at B800h: 00h-9Fh five waveforms, A0h-A9h frequency, AAh-AEh volume, AFh enable, C0h-DFh test
void scc_write_plus(uint8_t reg, uint8_t v) {
    memp[reg] = v;
    if (reg < 0x80) { scc_write(reg, v); return; }
    if (reg < 0xA0) { writes++; active = true; wave[4][reg & 31] = (int8_t)v; return; }
    if (reg < 0xB0) { scc_write((uint8_t)(0x80 + (reg - 0xA0)), v); return; }
    writes++;                                           // test register: ignored
}
void scc_set_plus(bool on) { plus_mode = on; if (!on) memcpy(wave[4], wave[3], 32); }
const uint8_t *scc_mem_plus(void) { return memp; }
bool scc_active(void) { return active; }
void scc_stats(uint32_t *w, uint8_t *e) { if (w) *w = writes; if (e) *e = enable; }

void scc_render(int32_t *acc, unsigned n, uint32_t rate_hz) {
    if (rate_hz != last_rate) { last_rate = rate_hz; for (int ch = 0; ch < 5; ch++) set_inc(ch, rate_hz); }
    for (int ch = 0; ch < 5; ch++) {
        if (!((enable >> ch) & 1) || !vol[ch]) continue;
        // period < 9 puts the 32-step waveform above 12 kHz: the real chip's output is an ultrasonic ripple that
        // the analog path removes, whereas sampling it at 44.1 kHz aliases into loud noise (drivers park channels
        // at period 0; Snatcher's snare came out as a blast, 2026-11-07)
        if (period[ch] < 9) continue;                     // openMSX notes: below 9 the chip stops stepping through the waveform
        int v = vol[ch] * gain_pct / 100; uint32_t ph = phase[ch], in = inc[ch]; const int8_t *w = wave[ch];
        for (unsigned i = 0; i < n; i++) { acc[i] += (int32_t)w[(ph >> 16) & 31] * v * 3; ph += in; }   // 5 x 127 x 15 x 3 = +-28575 at 100 %
        phase[ch] = ph;
    }
}
