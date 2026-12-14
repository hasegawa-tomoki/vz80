// host stand-in for the Pico SDK (tests/host/sdapi_test.c)
#pragma once
#include <stdint.h>
typedef uint64_t absolute_time_t;
extern uint32_t fake_ms;
static inline absolute_time_t get_absolute_time(void) { return fake_ms; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)t; }
static inline void sleep_ms(uint32_t ms) { (void)ms; }
