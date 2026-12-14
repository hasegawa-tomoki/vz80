#pragma once
#include <stdint.h>
#include <stdbool.h>
// Board 2.0 audio: PIO PWM on PIN_AUDIO_PWM (GPIO45) at about 44.1 kHz, ~10.7 bits. For now only a
// test tone generator (bring-up of the RC filter / J3 / SOUNDIN path); the SCC / MSX-Audio synthesis
// will feed the same DMA stream later. On board 1.0 GPIO45 is the LED: never call audio_init there.
bool audio_init(void);
const char *audio_init_reason(void);   // "ok", or why audio_init() failed (shown by `audio`)                 // claims a PIO1 state machine (after led_disable on a 1.0-style boot)
bool audio_ready(void);
void audio_tone(uint32_t hz, uint32_t level);   // sine at ~hz (quantised to 44100/2048 steps), level 0..100 %; hz 0 = silence
void audio_off(void);
uint32_t audio_rate_hz(void);          // actual PWM period rate
// Streaming mixer (SCC from cart.c, the turboR PCM DAC from msx.c): audio_poll() keeps the DMA ring filled
// a few milliseconds ahead of the output; call it from the console loop. Starts the stream on the first sound.
void audio_poll(void);
void audio_pcm_set(uint8_t v);         // turboR PCM: one 8-bit sample at 15750 Hz (80h = silence), queued and resampled
uint32_t audio_rendered(void);
void audio_pcm_gain(unsigned pct);   // turboR PCM level in percent (100 = DAC byte as is)
void audio_pcm_stats(uint32_t *in, uint32_t *out, uint32_t *drop, uint32_t *queued);
void audio_stream_off(void);           // back to silence (the test tone and the stream share the ring)
void audio_diag(void);
uint32_t audio_restarts(void);           // DMA channel restarts after a bus error/stop
void audio_stats(uint32_t *fills, uint32_t *underruns, bool *streaming);
