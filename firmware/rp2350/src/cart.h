#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
// Virtual cartridges: a shelf image copied into PSRAM and mapped into a slot cell (primary slot p,
// secondary slot s; s = 0 for the unexpanded cartridge slots 1 / 2) with the usual MegaROM mappers
// (plain, ASCII 8K/16K, Konami, Konami SCC without sound). Up to CART_MAX at once.
#define CART_MAX 11                                                  // running cartridges (settings keep 8 user cells; the turboR firmware adds up to 3 internal ones)
int cart_guess_type(const uint8_t *rom, uint32_t size);         // IMG_PLAIN / IMG_ASCII8 / ...
bool cart_parse_cell(const char *txt, int *p, int *s);          // "1", "2", "0-1", "3-3"
bool cart_set(int p, int s, int shelf_idx, uint8_t type, char *err, size_t n);   // type IMG_AUTO = guess
// Internal cartridge from a window of a shelf entry (off / len, len 0 = to the end): not saved in the settings, loaded
// again by msx_start (the turboR firmware: 3-3 Panasonic mapper, 0-3 title ROM, 0-2 MSX-MUSIC ROM).
bool cart_set_window(int p, int s, int shelf_idx, uint8_t type, uint32_t off, uint32_t len, char *err, size_t n);
void cart_sram_json(void);                                       // ASCII+SRAM cartridges: index, cell, shelf, size, dirty, loaded
uint8_t *cart_sram_ptr(int i, uint32_t *size);                  // the SRAM of running cartridge i (NULL if none)
void cart_sram_mark(int i, bool loaded, bool dirty);
void cart_eject(int p, int s);
void cart_unload(int p, int s);                                  // drop a running cartridge now, settings untouched (the firmware takes the cell)
bool cart_present(int p, int s);
int  cart_index(int p, int s);                                  // slot of the cart in that cell, -1 if none
bool cart_any_uses_shelf(int shelf_idx, int *p, int *s);
bool cart_pending_uses_shelf(int shelf_idx);                    // referenced by the configuration the next start will load
void cart_shelf_deleted(int i);
void cart_restore(void);                                         // from settings, at MSX start (after cart_unload_all)
bool cart_scc_present(char *cell, size_t n);                     // an SCC-capable cartridge runs (konami-scc / snatcher / sdsnatcher); cell = "1" / "0-2"
void cart_unload_all(void);
bool cart_restart_needed(void);                                  // pending configuration not yet applied
bool cart_pending_info(int p, int s, int *shelf, uint8_t *type, uint8_t *pages);   // the configuration the next start will load
const uint8_t *cart_read_ptr(int p, int s, uint16_t a);         // byte at Z80 address a, NULL if open bus
bool cart_write(int p, int s, uint16_t a, uint8_t v);           // mapper register write; true = banks changed
void cart_observe(int p, int s, uint16_t a, uint8_t v);         // run-time mapper detection (writes into the cartridge pages)
void cart_learn_poll(void);                                     // console loop: apply a corrected mapper type (restarts the MSX)
void cart_learn(int p, int s);                                  // console: watch this cart again (also for a user-chosen type)
bool cart_info(int p, int s, int *shelf, uint8_t *type, uint8_t *pages);   // for the slot map
bool cart_internal_info(int p, int s, int *shelf, uint32_t *off, uint8_t *type, uint8_t *pages);   // a running internal (firmware) cartridge in that cell
uint8_t cart_pages_of(int shelf_idx);                           // pages (bit n = page n) a cached ROM would take with its stored type
void cart_print_json(void);
