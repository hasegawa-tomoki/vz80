#pragma once
#include <stdint.h>
#include <stdbool.h>
// MSX-MUSIC (YM2413, ports 7Ch / 7Dh) for machines without the chip: the port writes go to an emulation
// (third_party/emu2413, MIT) instead of the bus, and audio.c mixes its output into the board 2.0 PWM stream.
// The chip runs on core 1 at its own 49716 Hz (it costs most of a core: 12-17 us per sample at 150 MHz), fed by
// a register queue from core 0, and fills a sample ring that the mixer on core 0 drains and resamples.
// mode (settings.fm): 0 auto (emulate unless the machine has an MSX-MUSIC ROM), 1 the machine's chip, 2 emulate.
void fm_init(void);
void fm_configure(unsigned mode, bool machine_has_fm);
void fm_set_mode(unsigned mode);                // `set fm`: keeps what the slot scan found
bool fm_emulated(void);                         // ports 7C / 7D are ours: nothing goes to the bus
bool fm_machine_has(void);                      // the slot scan found an MSX-MUSIC ROM on the machine
void fm_reset(void);                            // MSX reset
void fm_io_write(uint8_t port, uint8_t v);      // core 0
void fm_set_gain(unsigned pct);                 // 100 = as it comes, up to 400
bool fm_active(void);                           // a register was written since the reset: the mixer keeps streaming
void fm_render(int32_t *acc, unsigned n, uint32_t rate_hz);   // core 0: add n mixer samples to acc[]
bool fm_core1_poll(void);                       // core 1: apply queued writes, render a batch; false = nothing to do
void fm_print_stats(void);
