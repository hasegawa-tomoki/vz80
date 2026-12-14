// Command link to the ESP32: UART1 on board 1.0, SPI slave (PIO1 + DMA) on board 2.0. See link.h.
//
// SPI framing (both directions, the ESP32 clocks everything): a 16-byte header, then max(len_esp,
// len_rp) payload bytes rounded up to 4. Each side keeps one payload "in flight" until the other side
// acknowledges its sequence number in the next header (stop-and-wait; a corrupted frame is simply
// repeated). The RP prepares its next frame in the CS rising-edge interrupt, so the ESP32 must leave a
// few tens of microseconds between frames. `window` tells the ESP32 how much receive room the RP has.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "link.h"
#include "crash.h"
#include "settings.h"
#include "led.h"
#include "hardware/watchdog.h"
#include "pins.h"
#include "pico/stdlib.h"
#include "pico/stdio.h"
#include "pico/stdio/driver.h"
#include "pico/stdio_usb.h"
#include "hardware/uart.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "spi_slave.pio.h"

#define LUART uart1
#define RX_RING 8192                       // power of two; UART: DMA ring, SPI: filled from the CS interrupt
#define TX_RING 4096                       // SPI only: bytes waiting to go out
#define SPI_HDR 16
#define SPI_MAX 512
#define SPI_MAGIC 0xA5
#define F_RESET 1                          // header flag: the sender has not seen a valid frame from the peer since it started

typedef struct __attribute__((packed)) { uint8_t magic, seq; uint16_t len, window; uint8_t led[3], flags, ack, pad; uint16_t pcrc, hcrc; } spi_hdr_t;
_Static_assert(sizeof(spi_hdr_t) == SPI_HDR, "spi header size");

static void link_out_chars(const char *buf, int len);
static stdio_driver_t link_driver = { .out_chars = link_out_chars, .crlf_enabled = false };

static uint8_t rx_ring[RX_RING] __attribute__((aligned(RX_RING)));
static volatile uint32_t rx_rd, rx_wr_sw;          // rx_wr_sw: write index in SPI mode (free-running)
static int dma_rx = -1, dma_tx = -1;                // UART DMA channels
static uint32_t cur_baud = 115200;
static char line[256]; static unsigned n;
static char pending[256]; static bool have_pending;
static int fe_state; static void fe_pump(void); static bool fe_line(const char *l);   // async card fetch (below)
static int mode = LINK_UART; static bool dl_active; static volatile bool cs_seen; static int detected;
static uint32_t spi_since_ms, esp_reset_ms; static bool committed;   // SPI trial: pins switched on a CS edge, the board is 2.0 only once a valid frame arrived

// ---- SPI slave state ----
static uint8_t tx_ring[TX_RING]; static volatile uint32_t tx_rd, tx_wr;   // free-running indices
static uint8_t spi_rxbuf[SPI_HDR + SPI_MAX] __attribute__((aligned(4))), spi_txbuf[SPI_HDR + SPI_MAX + 4] __attribute__((aligned(4)));
static PIO spio; static int ssm = -1, dma_srx = -1, dma_stx = -1; static uint soff; static bool spi_claimed;
static volatile link_spi_stats_t st; static volatile bool rx_synced; static volatile uint32_t tx_inflight;
static uint16_t crc_tab[256];

// ---- background pieces ----
#define MAX_PIECES 264
static link_piece_t pieces[MAX_PIECES]; static unsigned piece_n, piece_i; static uint32_t piece_off; static bool sending, end_deferred;
static uint32_t tx_piece_ms, tx_stalls;   // UART: when the current DMA piece started; pieces given up (see link_pump)

static void crc_init(void) {
    for (unsigned i = 0; i < 256; i++) { uint16_t c = (uint16_t)(i << 8); for (int k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1); crc_tab[i] = c; }
}
static inline uint16_t __not_in_flash_func(crc16)(const uint8_t *p, uint32_t n) { uint16_t c = 0xFFFF; while (n--) c = (uint16_t)((c << 8) ^ crc_tab[(c >> 8) ^ *p++]); return c; }

// ---- receive ring (shared by both transports) ----
static void rx_dma_start(void) {
    dma_channel_config c = dma_channel_get_default_config(dma_rx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, __builtin_ctz(RX_RING));   // wrap the write address at the ring size
    channel_config_set_dreq(&c, uart_get_dreq(LUART, false));
    dma_channel_configure(dma_rx, &c, rx_ring, &uart_get_hw(LUART)->dr, 0x0FFFFFFF, true);
}
static inline uint32_t rx_wr(void) { return mode == LINK_SPI ? (rx_wr_sw & (RX_RING - 1)) : (uint32_t)(dma_channel_hw_addr(dma_rx)->write_addr - (uintptr_t)rx_ring) & (RX_RING - 1); }
static inline bool rx_avail(void) { return (rx_rd & (RX_RING - 1)) != rx_wr(); }
static inline uint8_t rx_get(void) { uint8_t c = rx_ring[rx_rd & (RX_RING - 1)]; rx_rd = (rx_rd + 1); return c; }

// ---- SPI frame handling (CS rising edge) ----
static void __not_in_flash_func(spi_arm)(void) {
    // next frame: resend the in-flight payload or take a fresh one from the ring
    uint32_t used = tx_wr - tx_rd;
    if (!tx_inflight) tx_inflight = used > SPI_MAX ? SPI_MAX : used;
    uint32_t len = tx_inflight;
    for (uint32_t i = 0; i < len; i++) spi_txbuf[SPI_HDR + i] = tx_ring[(tx_rd + i) & (TX_RING - 1)];
    spi_hdr_t *h = (spi_hdr_t *)spi_txbuf;
    h->magic = SPI_MAGIC; h->seq = st.tx_seq; h->len = (uint16_t)len;
    uint32_t rfree = RX_RING - 1 - (rx_wr_sw - rx_rd); h->window = rfree > 65535 ? 65535 : (uint16_t)rfree;
    led_rgb((uint8_t *)h->led); h->flags = rx_synced ? 0 : F_RESET; h->ack = st.rx_seq; h->pad = 0;
    h->pcrc = crc16(spi_txbuf + SPI_HDR, len); h->hcrc = crc16(spi_txbuf, SPI_HDR - 2);
    // Arm the whole buffer, not just our own payload: the master clocks max(its length, ours) bytes, and with
    // autopull an empty TX FIFO stalls the state machine, which then stops sampling MOSI too (every frame
    // carrying ESP data failed its payload CRC on the first 2.0 board, 2026-11-07). The CS interrupt aborts
    // whatever is left.
    uint32_t tlen = sizeof spi_txbuf;
    dma_channel_set_read_addr(dma_stx, spi_txbuf, false); dma_channel_set_trans_count(dma_stx, tlen, true);
    dma_channel_set_write_addr(dma_srx, spi_rxbuf, false); dma_channel_set_trans_count(dma_srx, SPI_HDR + SPI_MAX, true);
    pio_sm_set_enabled(spio, (uint)ssm, true);
}
static volatile uint32_t dbg_got, dbg_pay_got, dbg_pay_len; static uint8_t dbg_hdr[20]; static int dbg_rc = 99; static uint dbg_base = 99;   // last bad frame (bring-up diagnostics, shown by `link`)
static void __not_in_flash_func(spi_frame_end)(void) {
    crash_mark(100);
    uint32_t got = SPI_HDR + SPI_MAX - dma_channel_hw_addr(dma_srx)->transfer_count;
    dma_channel_abort(dma_srx); dma_channel_abort(dma_stx);
    pio_sm_set_enabled(spio, (uint)ssm, false);
    pio_sm_clear_fifos(spio, (uint)ssm);
    pio_sm_restart(spio, (uint)ssm);
    pio_sm_exec(spio, (uint)ssm, pio_encode_jmp(soff));
    st.frames++;
    spi_hdr_t *m = (spi_hdr_t *)spi_rxbuf;
    if (got < SPI_HDR || m->magic != SPI_MAGIC || crc16(spi_rxbuf, SPI_HDR - 2) != m->hcrc) { st.bad_hdr++; dbg_got = got; memcpy(dbg_hdr, spi_rxbuf, sizeof dbg_hdr); }
    else {
        st.last_ok_ms = to_ms_since_boot(get_absolute_time());
        if (!rx_synced || (m->flags & F_RESET)) { rx_synced = true; st.rx_seq = (uint8_t)(m->seq - 1); }   // adopt the peer's numbering
        if (tx_inflight && m->ack == st.tx_seq) { tx_rd += tx_inflight; st.tx_bytes += tx_inflight; tx_inflight = 0; st.tx_seq++; }
        if (m->len) {
            if (m->len > SPI_MAX || got < SPI_HDR + m->len || crc16(spi_rxbuf + SPI_HDR, m->len) != m->pcrc) { st.bad_pay++; dbg_pay_got = got; dbg_pay_len = m->len; }
            else if (m->seq == (uint8_t)(st.rx_seq + 1)) {
                uint32_t rfree = RX_RING - 1 - (rx_wr_sw - rx_rd);
                if (m->len > rfree) st.rx_drop++;
                else { for (uint32_t i = 0; i < m->len; i++) rx_ring[(rx_wr_sw + i) & (RX_RING - 1)] = spi_rxbuf[SPI_HDR + i]; rx_wr_sw += m->len; st.rx_seq = m->seq; st.rx_bytes += m->len; }
            }   // m->seq == rx_seq: a repeat of what we already took; anything else: out of step, the ack tells the peer
        }
    }
    crash_mark(101); spi_arm(); crash_mark(102);
}
static volatile uint32_t dbg_cs_irqs, dbg_cs_falls;
static void __not_in_flash_func(cs_irq)(uint gpio, uint32_t events) {
    dbg_cs_irqs++;
    if (gpio != PIN_LINK_CS) return;
    if (events & GPIO_IRQ_EDGE_FALL) dbg_cs_falls++;
    if (mode == LINK_SPI) { if (events & GPIO_IRQ_EDGE_RISE) spi_frame_end(); }
    else if ((events & GPIO_IRQ_EDGE_FALL) && !dl_active) cs_seen = true;
}

static bool spi_claim(void) {
    if (spi_claimed) return true;
    spio = pio1;
    if (!pio_can_add_program(spio, &spi_slave_program)) return false;
    int sm = pio_claim_unused_sm(spio, false); if (sm < 0) return false;
    int a = dma_claim_unused_channel(false), b = dma_claim_unused_channel(false);
    if (a < 0 || b < 0) { pio_sm_unclaim(spio, (uint)sm); if (a >= 0) dma_channel_unclaim((uint)a); if (b >= 0) dma_channel_unclaim((uint)b); return false; }
    ssm = sm; dma_srx = a; dma_stx = b;
    soff = pio_add_program(spio, &spi_slave_program);
    crc_init();
    dma_channel_config c = dma_channel_get_default_config(dma_stx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8); channel_config_set_read_increment(&c, true); channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(spio, (uint)ssm, true));
    dma_channel_configure(dma_stx, &c, &spio->txf[ssm], spi_txbuf, 0, false);
    c = dma_channel_get_default_config(dma_srx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8); channel_config_set_read_increment(&c, false); channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, pio_get_dreq(spio, (uint)ssm, false));
    dma_channel_configure(dma_srx, &c, spi_rxbuf, &spio->rxf[ssm], 0, false);
    spi_claimed = true;
    return true;
}

int link_mode(void) { return mode; }
int board_kind(void) { return settings.board ? (int)settings.board : detected ? detected : (int)settings.board_seen; }
const link_spi_stats_t *link_spi_stats(void) { return (const link_spi_stats_t *)&st; }

void link_set_mode(int m) {
    if (m == LINK_SPI) {
        if (mode == LINK_SPI) return;
        if (!spi_claim()) { printf("link: no PIO/DMA for SPI\n"); return; }
        uart_tx_wait_blocking(LUART);
        dma_channel_abort(dma_rx);
        pio_gpio_init(spio, PIN_LINK_SCK); pio_gpio_init(spio, PIN_LINK_MOSI); pio_gpio_init(spio, PIN_LINK_CS); pio_gpio_init(spio, PIN_LINK_MISO);
        gpio_set_pulls(PIN_LINK_CS, true, false);                        // idle high while the ESP32 is in reset
        pio_sm_set_consecutive_pindirs(spio, (uint)ssm, PIN_LINK_SCK, 2, false);   // SCK, MOSI in
        pio_sm_set_consecutive_pindirs(spio, (uint)ssm, PIN_LINK_CS, 1, false);    // CS in
        pio_sm_set_consecutive_pindirs(spio, (uint)ssm, PIN_LINK_MISO, 1, true);
        pio_sm_config c = spi_slave_program_get_default_config(soff);
        sm_config_set_out_pins(&c, PIN_LINK_MISO, 1);
        sm_config_set_in_pins(&c, PIN_LINK_MOSI);
        sm_config_set_jmp_pin(&c, PIN_LINK_CS);
        sm_config_set_out_shift(&c, false, true, 8);
        sm_config_set_in_shift(&c, false, true, 8);
        sm_config_set_clkdiv(&c, 1.0f);
        int rc = pio_sm_init(spio, (uint)ssm, soff, &c);
        dbg_rc = rc; dbg_base = pio_get_gpio_base(spio);
        rx_rd = rx_wr_sw = 0; tx_rd = tx_wr = 0; tx_inflight = 0; rx_synced = false; n = 0; have_pending = false;
        st.tx_seq = 1; st.rx_seq = 0; st.resync++;
        mode = LINK_SPI;
        spi_arm();
    } else {
        if (mode == LINK_UART) return;
        // Stop the state machine and drain its FIFOs before aborting the DMA channels: an abort of a channel that
        // is waiting on a PIO DREQ never completed and the console hung in `link uart` (watchdog, mark 11,
        // 2026-11-07). With the FIFOs cleared no DREQ is pending and the abort returns at once.
        pio_sm_set_enabled(spio, (uint)ssm, false); pio_sm_clear_fifos(spio, (uint)ssm);
        hw_clear_bits(&dma_hw->ch[dma_srx].ctrl_trig, DMA_CH0_CTRL_TRIG_EN_BITS); hw_clear_bits(&dma_hw->ch[dma_stx].ctrl_trig, DMA_CH0_CTRL_TRIG_EN_BITS);
        dma_channel_abort(dma_srx); dma_channel_abort(dma_stx);
        hw_set_bits(&dma_hw->ch[dma_srx].ctrl_trig, DMA_CH0_CTRL_TRIG_EN_BITS); hw_set_bits(&dma_hw->ch[dma_stx].ctrl_trig, DMA_CH0_CTRL_TRIG_EN_BITS);
        gpio_set_function(PIN_UART_RX, GPIO_FUNC_UART); gpio_set_function(PIN_UART_TX, GPIO_FUNC_UART_AUX);
        gpio_init(PIN_LINK_CS); gpio_set_dir(PIN_LINK_CS, GPIO_IN); gpio_pull_up(PIN_LINK_CS);   // ESP IO9 (strap, its pull-up is weak)
        gpio_init(PIN_LINK_MISO); gpio_put(PIN_LINK_MISO, settings.board != 1); gpio_set_dir(PIN_LINK_MISO, GPIO_OUT);   // "2.0 here" for the ESP32's board probe (`board 1` hides it: UART link on a 2.0 board)
        rx_rd = 0; n = 0; have_pending = false; rx_dma_start();
        mode = LINK_UART; cs_seen = false;
    }
}
void link_dl_begin(void) { dl_active = true; link_set_mode(LINK_UART); }
void link_dl_end(void) { dl_active = false; cs_seen = false; }

static void commit_board2(void) {
    if (committed) return;
    committed = true; detected = 2;
    printf("link: SPI frames from the ESP32: board 2.0\n");
    led_disable();                                                       // GPIO45 becomes the audio output
    if (settings.board_seen != 2) { settings.board_seen = 2; settings_save(); }
    extern bool audio_init(void); audio_init();
}
void link_note_esp_reset(void) { esp_reset_ms = to_ms_since_boot(get_absolute_time()) | 1; }
void link_task(void) {
    if (dl_active) return;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (mode == LINK_UART && cs_seen) {
        cs_seen = false;
        if (settings.board == 1) return;
        if (esp_reset_ms && now - esp_reset_ms < 3000) return;         // IO9 floats while the ESP32 restarts: not a CS
        link_set_mode(LINK_SPI); spi_since_ms = now | 1;                // trial: back to UART in 3 s unless frames arrive
    } else if (mode == LINK_SPI) {
        bool have_frame = st.last_ok_ms && (int32_t)(st.last_ok_ms - spi_since_ms) >= 0;
        if (have_frame && !committed) commit_board2();
        if (!have_frame && now - spi_since_ms > 3000) { link_set_mode(LINK_UART); }            // false alarm (1.0) or the ESP32 is not talking SPI yet
        else if (have_frame && now - st.last_ok_ms > 5000) { printf("link: no SPI frame for 5 s: back to UART\n"); link_set_mode(LINK_UART); }
    }
}

void link_init(void) {
    n = 0; have_pending = false; rx_rd = 0;
    dma_rx = dma_claim_unused_channel(true); dma_tx = dma_claim_unused_channel(true);
    uart_set_fifo_enabled(LUART, true);
    hw_set_bits(&uart_get_hw(LUART)->dmacr, UART_UARTDMACR_RXDMAE_BITS | UART_UARTDMACR_TXDMAE_BITS);
    rx_dma_start();
    gpio_init(PIN_LINK_MISO); gpio_put(PIN_LINK_MISO, settings.board != 1); gpio_set_dir(PIN_LINK_MISO, GPIO_OUT);
    gpio_set_irq_enabled_with_callback(PIN_LINK_CS, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true, cs_irq);
    gpio_pull_up(PIN_LINK_CS);                                           // the ESP32's own pull-up is weak and gone while it is held in reset
    // A known 2.0 board still boots on the UART: in SPI mode GPIO46 is the PIO's MISO and no longer says
    // "2.0 here", so an ESP32 that boots at the same time (MSX power-on) probed a low pin, chose the UART and
    // never tried SPI again (2026-11-07). On the UART the pin is high; the ESP32 starts SPI, its CS edges move
    // us over within milliseconds.
    if (board_kind() == 2) { committed = true; detected = 2; }
}

static uint32_t last_rx_ms;
uint32_t link_last_rx_ms(void) { return last_rx_ms; }
static char *poll_line(void) {
    while (rx_avail()) {
        char c = (char)rx_get();
        if (c == '\r') continue;
        if (c == '\n') { line[n] = 0; n = 0; if (line[0]) { last_rx_ms = to_ms_since_boot(get_absolute_time()); return line; } continue; }
        if (n < sizeof line - 1 && c >= 32 && c < 127) line[n++] = c;
    }
    return NULL;
}

char *link_poll(void) {
    fe_pump();
    if (fe_state == 2) return NULL;                 // a fetched body is coming in: no line parsing until it is complete
    if (sending) return NULL;                       // commands wait until the binary reply is out
    if (have_pending) { have_pending = false; strcpy(line, pending); return line; }
    char *l = poll_line();
    if (l && l[0] == '!') { fe_line(l); fe_pump(); return NULL; }
    return l;
}

// ---- output ----
static void tx_put(const uint8_t *p, uint32_t len) {
    while (len) {
        uint32_t room = TX_RING - (tx_wr - tx_rd);
        if (!room) {
            // the interrupt drains the ring one frame at a time; if the ESP32 stopped polling, give up after 2 s
            uint32_t now = to_ms_since_boot(get_absolute_time());
            if (!st.last_ok_ms || now - st.last_ok_ms > 2000) return;
            watchdog_update(); continue;
        }
        uint32_t k = len < room ? len : room;
        for (uint32_t i = 0; i < k; i++) tx_ring[(tx_wr + i) & (TX_RING - 1)] = p[i];
        __dmb(); tx_wr += k; p += k; len -= k;
    }
}
static void link_out_chars(const char *buf, int len) {
    if (mode == LINK_SPI) tx_put((const uint8_t *)buf, (uint32_t)len);
    else uart_write_blocking(LUART, (const uint8_t *)buf, len);
}
static void raw_puts(const char *s) { link_out_chars(s, (int)strlen(s)); }

void link_begin(void) { stdio_set_driver_enabled(&stdio_usb, false); stdio_set_driver_enabled(&link_driver, true); }
static void end_now(void) { printf("\x1e\n"); stdio_set_driver_enabled(&link_driver, false); stdio_set_driver_enabled(&stdio_usb, true); }
void link_end(void) { if (sending) end_deferred = true; else end_now(); }

bool link_request(const char *req, char *reply, size_t rn, unsigned timeout_ms) {
    if (sending || fe_state == 1 || fe_state == 2) return false;
    raw_puts("?"); raw_puts(req); raw_puts("\n");
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    while (!time_reached(end)) {
        char *l = poll_line();
        if (!l) continue;
        if (l[0] == '!') { strncpy(reply, l + 1, rn - 1); reply[rn - 1] = 0; return true; }
        if (!have_pending) { strcpy(pending, l); have_pending = true; }
    }
    return false;
}

// Part of a card file through the ESP32: "?rd OFF LEN PATH" -> "!rd N US" + N bytes (US: the card read on the ESP32,
// microseconds). Asynchronous: link_fetch_begin() sends the request; the header line and the body are taken by
// fe_pump()/fe_line() from link_poll() (console loop) or link_fetch_poll(). One request at a time; console-loop
// context only (hdcache.c fills lines with it in the background, and fetches a missing granule synchronously).
// fe_state: 0 idle, 1 header awaited, 2 body, 3 done, 4 error (declared above)
static uint8_t *fe_dst; static uint32_t fe_len, fe_left, fe_got, fe_us; static absolute_time_t fe_deadline;
static void fe_pump(void) {
    if (fe_state == 2) { while (fe_left && rx_avail()) { fe_dst[fe_got++] = rx_get(); fe_left--; } if (!fe_left) fe_state = 3; }
    if ((fe_state == 1 || fe_state == 2) && time_reached(fe_deadline)) fe_state = 4;
}
static bool fe_line(const char *l) {   // a '!' line while the header is awaited
    if (fe_state != 1) return false;
    if (strncmp(l, "!rd ", 4)) { fe_state = 4; return true; }            // "!err ..."
    char *e; unsigned long nn = strtoul(l + 4, &e, 10), us = strtoul(e, NULL, 10);
    if (nn > fe_len) { fe_state = 4; return true; }
    fe_us = (uint32_t)us; fe_left = (uint32_t)nn; fe_got = 0; fe_state = fe_left ? 2 : 3;
    return true;
}
bool link_fetch_begin(const char *path, uint32_t off, uint32_t len, uint8_t *dst, unsigned timeout_ms) {
    if (sending || fe_state == 1 || fe_state == 2 || len == 0 || len > 4096) return false;
    fe_dst = dst; fe_len = len; fe_got = 0; fe_left = 0; fe_state = 1; fe_deadline = make_timeout_time_ms(timeout_ms);
    char hdr[48]; snprintf(hdr, sizeof hdr, "?rd %lu %lu ", (unsigned long)off, (unsigned long)len);
    raw_puts(hdr); raw_puts(path); raw_puts("\n");
    return true;
}
int link_fetch_poll(uint32_t *esp_us) {
    fe_pump();
    if (fe_state == 1) {
        char *l = poll_line();
        if (l) { if (l[0] == '!') fe_line(l); else if (!have_pending) { strcpy(pending, l); have_pending = true; } }
        fe_pump();
    }
    if (fe_state == 3) { fe_state = 0; if (esp_us) *esp_us = fe_us; return (int)fe_got; }
    if (fe_state == 4) { fe_state = 0; return -1; }
    return 0;
}
// Any other request answered in the "?rd" form ("!rd N US" + N bytes, N <= cap; sdapi.c: "?ls", "?mount"), blocking. -1 on error.
int link_query(const char *req, uint8_t *dst, uint32_t cap, unsigned timeout_ms) {
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    while (sending && !time_reached(end)) { link_pump(); watchdog_update(); }
    if (sending || fe_state == 1 || fe_state == 2 || cap == 0 || cap > 4096) return -1;
    fe_dst = dst; fe_len = cap; fe_got = 0; fe_left = 0; fe_state = 1; fe_deadline = make_timeout_time_ms(timeout_ms);
    raw_puts("?"); raw_puts(req); raw_puts("\n");
    for (;;) { int r = link_fetch_poll(NULL); if (r) return r; watchdog_update(); }
}
bool link_fetch_busy(void) { return fe_state == 1 || fe_state == 2; }
int link_fetch(const char *path, uint32_t off, uint32_t len, uint8_t *dst, unsigned timeout_ms, uint32_t *esp_us) {
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    while (sending && !time_reached(end)) { link_pump(); watchdog_update(); }   // a binary reply of ours is going out: the ESP32 reads raw bytes until it is complete
    if (!link_fetch_begin(path, off, len, dst, timeout_ms)) return -1;
    for (;;) { int r = link_fetch_poll(esp_us); if (r) return r; watchdog_update(); }
}

void link_set_baud(uint32_t baud) { if (mode != LINK_UART) return; uart_tx_wait_blocking(LUART); sleep_ms(2); uart_set_baudrate(LUART, baud); cur_baud = baud; }

bool link_send_pieces(const link_piece_t *p, unsigned count) {
    if (sending || count > MAX_PIECES) return false;
    memcpy(pieces, p, count * sizeof *p); piece_n = count; piece_i = 0; piece_off = 0; sending = true; end_deferred = false;
    if (mode == LINK_UART) uart_tx_wait_blocking(LUART);
    return true;
}
bool link_sending(void) { return sending; }

void link_pump(void) {
    if (!sending) return;
    if (mode == LINK_SPI) {
        // copy as much as fits into the ring; the CS interrupt sends it
        while (piece_i < piece_n) {
            uint32_t room = TX_RING - (tx_wr - tx_rd); if (!room) return;
            const link_piece_t *pc = &pieces[piece_i];
            uint32_t left = pc->len - piece_off, k = left < room ? left : room;
            tx_put((const uint8_t *)pc->p + piece_off, k); piece_off += k;
            if (piece_off >= pc->len) { piece_i++; piece_off = 0; }
        }
        sending = false;
        if (end_deferred) { end_deferred = false; end_now(); }
        return;
    }
    if (dma_channel_is_busy(dma_tx)) {
        // Last resort: a transfer that does not move for 2 s is dropped so that `sending` cannot stay set for good
        // (the ESP32 times out on the short body and drains). Not expected now that the DMA reads SRAM only.
        if (to_ms_since_boot(get_absolute_time()) - tx_piece_ms < 2000) return;
        dma_channel_abort(dma_tx); tx_stalls++; piece_i = piece_n; piece_off = 0;
        sending = false; if (end_deferred) { end_deferred = false; end_now(); }
        return;
    }
    if (piece_i >= piece_n) {
        uart_tx_wait_blocking(LUART);
        sending = false;
        if (end_deferred) { end_deferred = false; end_now(); }
        return;
    }
    // The DMA reads SRAM only: a piece in PSRAM (the VRAM shadow) goes through tx_ring (idle on the UART; the SPI
    // path uses it as its ring). Read directly through the XIP window, the DMA wedged whenever the QMI left XIP
    // (flash writes, far-flash reads for the disk images) and the link looked dead (board 1.0, 2026-11-13).
    const link_piece_t *pc = &pieces[piece_i];
    uint32_t left = pc->len - piece_off, k = left < TX_RING ? left : TX_RING;
    memcpy(tx_ring, (const uint8_t *)pc->p + piece_off, k);
    piece_off += k; if (piece_off >= pc->len) { piece_i++; piece_off = 0; }
    dma_channel_config c = dma_channel_get_default_config(dma_tx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, uart_get_dreq(LUART, true));
    dma_channel_configure(dma_tx, &c, &uart_get_hw(LUART)->dr, tx_ring, k, true);
    tx_piece_ms = to_ms_since_boot(get_absolute_time());
}
bool link_wait_idle(unsigned timeout_ms) {
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    while (sending && !time_reached(end)) { link_pump(); watchdog_update(); }
    return !sending;
}
void link_flash_guard(void) { if (mode == LINK_UART && sending) link_wait_idle(1500); }   // before exiting XIP: let a UART DMA from PSRAM finish


int link_rx_getc(void) { return rx_avail() ? rx_get() : -1; }
// Diagnostics: UART receive status (sticky error flags) and ring fill, or the SPI frame counters.
void link_stat_print(void) {
    printf("spi trials: frames=%lu bad_hdr=%lu resync=%lu; last bad frame: got=%lu bytes:", (unsigned long)st.frames, (unsigned long)st.bad_hdr, (unsigned long)st.resync, (unsigned long)dbg_got);
    for (unsigned i = 0; i < sizeof dbg_hdr; i++) printf(" %02x", dbg_hdr[i]); printf("\n");
    printf("last bad payload: got=%lu len=%lu\n", (unsigned long)dbg_pay_got, (unsigned long)dbg_pay_len);
    printf("cs: irqs=%lu falls=%lu seen=%d dl_active=%d esp_reset_ms=%lu now=%lu committed=%d detected=%d gpio44=%d irq_en=%08lx\n", (unsigned long)dbg_cs_irqs, (unsigned long)dbg_cs_falls, cs_seen, dl_active, (unsigned long)esp_reset_ms, (unsigned long)to_ms_since_boot(get_absolute_time()), committed, detected, gpio_get(PIN_LINK_CS), (unsigned long)io_bank0_hw->proc0_irq_ctrl.inte[PIN_LINK_CS / 8]);
    if (spi_claimed) printf("pio: init rc=%d base=%u off=%u pc=%u enabled=%u pinctrl=%08lx execctrl=%08lx rxlevel=%u dma_rx_count=%lu\n", dbg_rc, dbg_base, soff, pio_sm_get_pc(spio, (uint)ssm), (unsigned)((spio->ctrl >> ssm) & 1), (unsigned long)spio->sm[ssm].pinctrl, (unsigned long)spio->sm[ssm].execctrl, (unsigned)pio_sm_get_rx_fifo_level(spio, (uint)ssm), (unsigned long)dma_channel_hw_addr(dma_srx)->transfer_count);
    if (mode == LINK_SPI) {
        printf("spi frames=%lu bad_hdr=%lu bad_pay=%lu drop=%lu resync=%lu tx=%lu rx=%lu ok_ago=%lu ms seq tx=%u rx=%u inflight=%lu ring tx=%lu rx=%lu\n",
               (unsigned long)st.frames, (unsigned long)st.bad_hdr, (unsigned long)st.bad_pay, (unsigned long)st.rx_drop, (unsigned long)st.resync, (unsigned long)st.tx_bytes, (unsigned long)st.rx_bytes,
               (unsigned long)(to_ms_since_boot(get_absolute_time()) - st.last_ok_ms), st.tx_seq, st.rx_seq, (unsigned long)tx_inflight, (unsigned long)(tx_wr - tx_rd), (unsigned long)(rx_wr_sw - rx_rd));
        return;
    }
    uint32_t rsr = uart_get_hw(LUART)->rsr, wr = rx_wr(), avail = (wr - (rx_rd & (RX_RING - 1))) & (RX_RING - 1);
    printf("uart tx sending=%d pieces=%u/%u stalls=%lu\n", sending ? 1 : 0, piece_i, piece_n, (unsigned long)tx_stalls);
    printf("uart rsr=%02lx (OE=%lu BE=%lu PE=%lu FE=%lu) ring wr=%lu rd=%lu avail=%lu baud=%lu\n", (unsigned long)rsr, (rsr >> 3) & 1, (rsr >> 2) & 1, (rsr >> 1) & 1, rsr & 1, (unsigned long)wr, (unsigned long)(rx_rd & (RX_RING - 1)), (unsigned long)avail, (unsigned long)cur_baud);
    uart_get_hw(LUART)->rsr = 0xF;   // clear
}
bool link_rx_read(uint8_t *dst, uint32_t cnt, unsigned timeout_ms) {
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    for (uint32_t i = 0; i < cnt; ) {
        if (rx_avail()) { dst[i++] = rx_get(); end = make_timeout_time_ms(timeout_ms); }
        else if (time_reached(end)) return false;
        else watchdog_update();
    }
    return true;
}
