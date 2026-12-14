#pragma once
#include <stdint.h>
#include <stdbool.h>
// SD card API for programs on the MSX (docs/sdapi.md): commands 10h-16h of the vz80 disk port (vzdisk.c). The MSX lists
// the card, asks for an image to be mounted / ejected and restarts itself, like the Web UI's card browser does.
// File names cross the port in Shift_JIS; the card and the ESP32 use UTF-8.
uint8_t sdapi_cmd(uint8_t cmd, uint8_t *buf);            // buf: the port's 512-byte buffer (arguments in, reply out); returns the status
void sdapi_poll(void);                                    // console loop: deferred eject / restart, job timeout
void sdapi_job_done(bool ok, const char *msg);            // console `sdjob ok|err TEXT` from the ESP32: the mount it ran has finished
