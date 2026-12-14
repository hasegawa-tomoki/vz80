// Runs tools/trdump/trdump.com on the vz80 Z80 core with a fake MSX-DOS (BDOS at 0005h, RDSLT at 000Ch)
// and fake slots, then checks the files it wrote. usage: trdump_sim trdump.com OUTDIR [ALL|FIRM|FIRMST]
// FIRM: a fake FS-A1GT firmware behind a Panasonic mapper in slot 3-3 (512 banks); FIRMST: 256 banks mirrored.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "z80.h"
#include "z80_mem.h"

uint8_t host_mem[65536], host_port_in[65536];
uint32_t host_io_log[64][2]; int host_io_n;

// fake machine: slot ids as the BIOS encodes them (bit 7 expanded, bits 0-1 primary, bits 2-3 secondary)
static unsigned pbank[8]; static int fw_banks = 512;   // Panasonic mapper state of slot 3-3 (fake firmware)
static uint8_t fw_byte(unsigned bank, uint16_t off) {   // the fake firmware: bank 0 starts with "AB", every bank its own pattern
    bank %= (unsigned)fw_banks;
    if (bank == 0 && off < 2) return "AB"[off];
    uint32_t h = (bank * 2654435761u) ^ (off * 40503u) ^ 0x5A5A; return (uint8_t)(h >> 11);
}
static void fake_write(uint8_t slot, uint16_t a, uint8_t v) {   // WRSLT
    if (slot != 0x8F) return;
    if (a >= 0x6000 && a < 0x7FF0) { unsigned r = (a & 0x1C00) >> 10; if (r == 5 || r == 6) r ^= 3; pbank[r] = (pbank[r] & 0x100) | v; }
    else if (a == 0x7FF8) for (int r = 0; r < 8; r++) pbank[r] = (pbank[r] & 0xFF) | ((v >> r) & 1 ? 0x100 : 0);
}
static uint8_t fake(uint8_t slot, uint16_t a) {
    int pg = a >> 14; uint32_t h = (slot * 2654435761u) ^ (a * 40503u);
    uint8_t v = (uint8_t)(h >> 13);
    if (slot == 0x8F) return pg == 3 ? 0xFF : fw_byte(pbank[a >> 13], a & 0x1FFF);
    switch (slot) {
        case 0x80: if (pg <= 1) { if (a == 0x002D) return 3; return v; } return 0xFF;               // 0-0 MAIN 32 KB (id byte 002Dh = turboR)
        case 0x87: if (pg <= 2) { if ((a & 0x3FFF) < 2) return "AB"[a & 1]; return v; } return 0xFF;  // 3-1 SUB + Kanji (id 80h | 3 | 1<<2)
        case 0x8B: if (pg == 1) { if ((a & 0x3FFF) < 2) return "AB"[a & 1]; return v; } return 0xFF;  // 3-2 disk ROM
        case 0x8C: if (pg == 1) return v; return 0xFF;                                              // 0-3 title ROM (no header)
        case 0x02: if (pg == 1) return (uint8_t)(a & 0xFF); return 0xFF;                           // cartridge, data without header
        default: return 0xFF;
    }
}
static char outdir[512]; static FILE *fcur; static uint16_t dta; static int strout_n;
static void bdos(z80_t *z) {
    switch (z->c) {
        case 0x09: { uint16_t p = z->de; while (host_mem[p] != '$') { putchar(host_mem[p]); p++; strout_n++; } break; }
        case 0x16: { char name[16], path[600]; int n = 0; for (int i = 1; i <= 8; i++) if (host_mem[z->de + i] != ' ') name[n++] = host_mem[z->de + i]; name[n++] = '.';
                     for (int i = 9; i <= 11; i++) if (host_mem[z->de + i] != ' ') name[n++] = host_mem[z->de + i]; name[n] = 0;
                     snprintf(path, sizeof path, "%s/%s", outdir, name); if (fcur) fclose(fcur); fcur = fopen(path, "wb"); z->a = fcur ? 0 : 0xFF; break; }
        case 0x1A: dta = z->de; break;
        case 0x26: { uint16_t rec = host_mem[z->de + 0x0E] | (host_mem[z->de + 0x0F] << 8); uint32_t n = (uint32_t)z->hl * rec;
                     if (!fcur || fwrite(host_mem + dta, 1, n, fcur) != n) { z->a = 1; break; } z->a = 0; break; }
        case 0x10: if (fcur) fclose(fcur); fcur = NULL; z->a = 0; break;
        case 0x00: exit(0);
        default: fprintf(stderr, "unexpected BDOS %02x\n", z->c); exit(3);
    }
}
static void ret(z80_t *z) { z->pc = host_mem[z->sp] | (host_mem[z->sp + 1] << 8); z->sp += 2; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: trdump_sim trdump.com OUTDIR [ALL]\n"); return 2; }
    snprintf(outdir, sizeof outdir, "%s", argv[2]);
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    size_t n = fread(host_mem + 0x100, 1, 0xE000, f); fclose(f);
    memset(host_mem + 0xF000, 0, 0x1000);
    host_mem[0xFCC1] = 0x80; host_mem[0xFCC2] = 0; host_mem[0xFCC3] = 0; host_mem[0xFCC4] = 0x80;   // EXPTBL
    for (int i = 0; i < 4; i++) host_mem[0xF341 + i] = 0x83;                                     // RAMAD: 3-0
    host_mem[0xFAF8] = 0x87;                                                                       // EXBRSA: 3-1
    const char *cmd = argc > 3 ? argv[3] : ""; host_mem[0x80] = (uint8_t)(strlen(cmd) + (cmd[0] ? 1 : 0));
    if (!strcmp(cmd, "FIRMST")) { fw_banks = 256; cmd = "FIRM"; }
    host_mem[0x81] = ' '; strcpy((char *)host_mem + 0x82, cmd);
    z80_t z; memset(&z, 0, sizeof z); z80_reset(&z); z.pc = 0x100; z.sp = 0xF000;
    for (unsigned long steps = 0; steps < 200000000ul; steps++) {
        if (z.pc == 0x0005) { bdos(&z); ret(&z); continue; }
        if (z.pc == 0x000C) { z.a = fake(z.a, z.hl); z.iff1 = z.iff2 = 0; ret(&z); continue; }
        if (z.pc == 0x0014) { fake_write(z.a, z.hl, z.e); z.iff1 = z.iff2 = 0; ret(&z); continue; }
        if (z.pc < 0x100) { fprintf(stderr, "stray jump to %04x\n", z.pc); return 3; }
        z80_step(&z);
    }
    fprintf(stderr, "did not finish (%zu bytes loaded)\n", n); return 3;
}
