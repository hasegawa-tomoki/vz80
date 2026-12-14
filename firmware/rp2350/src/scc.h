#pragma once
#include <stdint.h>
#include <stdbool.h>
// Konami SCC (the sound part of the Konami SCC MegaROM mapper): 5 wavetable channels, mapped at
// 9800h-9FFFh while bank register 3 (8000h-9FFFh) holds 3Fh. The cartridge code (cart.c) routes the
// reads and writes here; audio.c renders the sound into the board 2.0 PWM stream.
void scc_reset(void);
void scc_write(uint8_t reg, uint8_t v);          // reg = address & FFh
const uint8_t *scc_mem(void);                    // 256-byte readable image (waveforms readable, the rest as written)
void scc_write_plus(uint8_t reg, uint8_t v);     // SCC+ register layout (B800h window, mode register BFFEh bit 5)
void scc_set_plus(bool on);
void scc_set_gain(unsigned pct);                 // SCC level, 100 = as designed (audio.c mixes with the PCM), up to 400 (clipped in the mixer)
const uint8_t *scc_mem_plus(void);
bool scc_active(void);                           // something has been written since the reset
void scc_render(int32_t *acc, unsigned n, uint32_t rate_hz);   // add n samples (about +-28000 full scale) to acc[]
void scc_stats(uint32_t *writes, uint8_t *enable);
