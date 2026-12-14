/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * sio_test.c - unit test for SIO0, the controller and memory card port
 * (src/core/sio.c), driven through its registers exactly as the BIOS drives
 * it, against psx-spx controllersandmemorycards.md:
 *   :50-66     device addressing: 01h pad, 81h card, nothing else answers;
 *              port 2 (CTRL.13) with nothing plugged answers nothing
 *   :68-75     /ACK interrupt after every byte but the last
 *   :330-347   the read sequence: Hi-Z, ID, 5Ah, swlo, swhi (+ adc0..3)
 *   :356-382   IDs: 5A41h digital, 5A73h analog, 5A53h stick, 5AF3h config
 *   :401-432   button bits, active-low; adc 80h at centre
 *   :482-489   LED=Green: L3/R3 forced released and the buttons re-arranged
 *              (bit9=L1 bit10=[] bit11=/\ bit12=R1 bit15=R2)
 *   :1235      config-mode transfers are always 9 bytes
 *   :1260-1281 43h enters config mode and answers like 42h; :1283-1289 config
 *              42h forces the analog response; :1298-1306 43h exits
 *   :1308-1327 44h sets the LED (00h digital, 01h analog, others ignored)
 *   :1329-1337 45h reports Typ 01h and the LED state
 *   :1274-1281 the watchdog: ~1 s without communication resets to digital
 *   :2352-2368 memory card read: FLAG 5Ah 5Dh, 5Ch 5Dh, address, 128 bytes,
 *              CHK = MSB^LSB^data, 47h
 *   :2370-2374 invalid sector: confirmed address FFFFh, transfer aborts
 *   :2377-2390 write: 47h good, 4Eh bad checksum, FFh bad sector
 *   :2393-2405 Get ID: 5Ch 5Dh 04h 00h 00h 80h
 *   :2413-2416 invalid command aborts
 *   :2418-2425 FLAG starts at 08h and is cleared by a write, not by a read
 */
#include "../src/utils/platform.c"   /* first: it sets the POSIX feature macro */
#include <stdio.h>
#include <string.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
LogLevel log_get_current_level(void) { return LOG_LEVEL_SILENT; }

#include "../src/core/sio.c"

static int g_irq7;
void interconnect_set_irq_line(Interconnect* inter, uint32_t irq, bool level) {
    (void)inter;
    if (irq == IRQ_CTRLMEMCARD && level) g_irq7++;
}
static int g_sio_event_due;
void eventq_schedule(struct Interconnect* sys, EventQueueType event, uint32_t cycles) {
    (void)sys; (void)cycles;
    if (event == EVQ_SIO) g_sio_event_due = 1;
}

static int g_fail = 0, g_checks = 0;

#define CHECK(cond, ...) do {                                   \
    g_checks++;                                                 \
    if (!(cond)) {                                              \
        g_fail++;                                               \
        printf("FAIL %s:%d: ", __FILE__, __LINE__);             \
        printf(__VA_ARGS__);                                    \
        printf("\n");                                           \
    }                                                           \
} while (0)

static Interconnect g_inter;
static Sio* g_sio;

#define C_TXEN   (1u << 0)
#define C_SELECT (1u << 1)
#define C_ACK    (1u << 4)
#define C_ACKIEN (1u << 12)
#define C_PORT2  (1u << 13)

static Sio* fresh(void) {
    memset(&g_inter, 0, sizeof(g_inter));
    g_sio = &g_inter.sio;
    sio_init(g_sio);
    sio_set_interconnect(g_sio, &g_inter);
    sio_set_controller_connected(g_sio, true);
    g_irq7 = 0;
    return g_sio;
}

/* /CS low on a port, with the /ACK interrupt enabled, as the BIOS does it. */
static void select_port(int port) {
    sio_write16(g_sio, 0x0A, (uint16_t)(C_TXEN | C_SELECT | C_ACKIEN | (port == 2 ? C_PORT2 : 0)));
}
static void deselect(void) { sio_write16(g_sio, 0x0A, 0); }

/* One byte each way. *acked tells whether the device asked for another. */
static uint8_t xfer(uint8_t tx, int* acked) {
    int before = g_irq7;
    g_sio_event_due = 0;
    sio_write8(g_sio, 0x00, tx);
    if (g_sio_event_due) sio_execute_event(g_sio);
    if (acked) *acked = g_irq7 > before;
    /* Acknowledge, as the kernel does between bytes. */
    sio_write16(g_sio, 0x0A, (uint16_t)(sio_read16(g_sio, 0x0A) | C_ACK));
    return sio_read8(g_sio, 0x00);
}

/* A whole packet: returns the reply length (bytes until the device stopped
 * acknowledging, the unacknowledged last byte included). */
static int packet(int port, const uint8_t* tx, int n, uint8_t* rx) {
    select_port(port);
    int len = 0;
    for (int i = 0; i < n; i++) {
        int ack = 0;
        rx[i] = xfer(tx[i], &ack);
        len = i + 1;
        if (!ack) break;
    }
    deselect();
    return len;
}

static int poll_pad(uint8_t* rx) {
    static const uint8_t cmd[9] = { 0x01, 0x42, 0, 0, 0, 0, 0, 0, 0 };
    return packet(1, cmd, 9, rx);
}

/* --- pad -------------------------------------------------------------------- */

static void test_digital(void) {
    fresh();
    uint8_t rx[16];

    /* :330-347 and :380: digital, all released. */
    sio_set_button_state(g_sio, 0xFFFF);
    int len = poll_pad(rx);
    CHECK(len == 5, "digital packet length %d", len);
    CHECK(rx[1] == 0x41 && rx[2] == 0x5A, "digital ID %02x %02x", rx[1], rx[2]);
    CHECK(rx[3] == 0xFF && rx[4] == 0xFF, "released switches %02x %02x", rx[3], rx[4]);
    CHECK(g_irq7 == 4, "/ACK interrupts %d, want 4 (none after the last byte)", g_irq7);

    /* :405-432 bits: Start (3) and Cross (14) pressed. */
    sio_set_button_state(g_sio, (uint16_t)~((1u << 3) | (1u << 14)));
    poll_pad(rx);
    CHECK(rx[3] == (uint8_t)~(1u << 3) && rx[4] == (uint8_t)~(1u << 6), "switches %02x %02x",
          rx[3], rx[4]);

    /* :50-66: only 01h addresses the pad; port 2 is empty. */
    static const uint8_t bad[3] = { 0x02, 0x42, 0x00 };
    len = packet(1, bad, 3, rx);
    CHECK(len == 1, "address 02h answered (%d bytes)", len);
    static const uint8_t p2[3] = { 0x01, 0x42, 0x00 };
    len = packet(2, p2, 3, rx);
    CHECK(len == 1 && rx[0] == 0xFF, "empty port 2 answered (%d bytes, %02x)", len, rx[0]);

    /* A disconnected pad answers nothing: Hi-Z. */
    sio_set_controller_connected(g_sio, false);
    len = poll_pad(rx);
    CHECK(len == 1 && rx[0] == 0xFF, "disconnected pad answered");
}

static void test_analog(void) {
    fresh();
    uint8_t rx[16];
    sio_set_pad_mode(g_sio, SIO_PAD_ANALOG);
    sio_set_button_state(g_sio, (uint16_t)~(1u << 1));   /* L3 */
    sio_set_analog_state(g_sio, -32768, 0, 32767, 0);
    int len = poll_pad(rx);
    CHECK(len == 9, "analog packet length %d", len);
    CHECK(rx[1] == 0x73 && rx[2] == 0x5A, "analog ID %02x", rx[1]);
    CHECK(rx[3] == (uint8_t)~(1u << 1), "L3 in analog mode %02x", rx[3]);
    /* :423-428: adc0/1 right stick, adc2/3 left stick. */
    CHECK(rx[5] == 0xFF && rx[6] == 0x80 && rx[7] == 0x00 && rx[8] == 0x80,
          "adc %02x %02x %02x %02x", rx[5], rx[6], rx[7], rx[8]);

    /* :482-489 LED=Green. */
    sio_set_pad_mode(g_sio, SIO_PAD_STICK);
    sio_set_button_state(g_sio, (uint16_t)~(1u << 1));   /* L3: disabled in this mode */
    poll_pad(rx);
    CHECK(rx[1] == 0x53, "stick ID %02x", rx[1]);
    CHECK(rx[3] == 0xFF, "stick mode passed L3 through: %02x", rx[3]);

    /* Re-arranged: physical L1 (normally bit 10) arrives at bit 9, square
     * (normally 15) at 10, triangle (12) at 11, R1 (11) at 12, R2 (9) at 15. */
    static const struct { int phys, wire; const char* name; } map[] = {
        { 10,  9, "L1" }, { 15, 10, "Square" }, { 12, 11, "Triangle" },
        { 11, 12, "R1" }, {  9, 15, "R2" },     {  8,  8, "L2" },
        { 13, 13, "Circle" }, { 14, 14, "Cross" }, { 4, 4, "Up" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        sio_set_button_state(g_sio, (uint16_t)~(1u << map[i].phys));
        poll_pad(rx);
        uint16_t wire = (uint16_t)(rx[3] | (rx[4] << 8));
        CHECK(wire == (uint16_t)~(1u << map[i].wire), "stick mode %s: %04x, want bit %d",
              map[i].name, wire, map[i].wire);
    }
}

static int config_cmd(uint8_t cmd, uint8_t p3, uint8_t p4, uint8_t* rx) {
    uint8_t tx[9] = { 0x01, cmd, 0x00, p3, p4, 0, 0, 0, 0 };
    return packet(1, tx, 9, rx);
}

static void test_config(void) {
    fresh();
    uint8_t rx[16];
    sio_set_button_state(g_sio, (uint16_t)~(1u << 0));   /* Select */

    /* :1260-1270: 43h from normal mode answers like 42h. */
    int len = config_cmd(0x43, 0x01, 0x00, rx);
    CHECK(len == 5 && rx[1] == 0x41 && rx[3] == 0xFE, "43h enter from digital: len %d id %02x sw %02x",
          len, rx[1], rx[3]);

    /* :1283-1289 config 42h: F3h, always 9 bytes, analog forced. */
    len = config_cmd(0x42, 0, 0, rx);
    CHECK(len == 9 && rx[1] == 0xF3 && rx[2] == 0x5A, "config 42h len %d id %02x", len, rx[1]);

    /* :1329-1337 45h: Typ 01h, LED off, the constants. */
    len = config_cmd(0x45, 0, 0, rx);
    CHECK(len == 9 && rx[3] == 0x01 && rx[4] == 0x02 && rx[5] == 0x00 && rx[6] == 0x02 && rx[7] == 0x01,
          "45h %02x %02x %02x %02x %02x", rx[3], rx[4], rx[5], rx[6], rx[7]);

    /* :1308-1318 44h Led=01h: analog; Led=02h ignored. */
    config_cmd(0x44, 0x01, 0x00, rx);
    config_cmd(0x45, 0, 0, rx);
    CHECK(rx[5] == 0x01, "LED after 44h 01h: %02x", rx[5]);
    config_cmd(0x44, 0x02, 0x00, rx);
    config_cmd(0x45, 0, 0, rx);
    CHECK(rx[5] == 0x01, "44h 02h was not ignored: %02x", rx[5]);

    /* :1298-1306 43h 00h exits; the pad is now analog. */
    len = config_cmd(0x43, 0x00, 0x00, rx);
    CHECK(len == 9 && rx[1] == 0xF3 && rx[3] == 0 && rx[4] == 0, "43h exit reply");
    len = poll_pad(rx);
    CHECK(len == 9 && rx[1] == 0x73, "after exit: len %d id %02x", len, rx[1]);

    /* :1274-1281 watchdog: armed by entering config mode; ~1 s of silence
     * resets the pad to digital. */
    g_inter.cpu_cycle_counter += 33868800u / 2;
    poll_pad(rx);
    CHECK(rx[1] == 0x73, "watchdog fired after 0.5 s");
    g_inter.cpu_cycle_counter += 33868800u + 1000;
    len = poll_pad(rx);
    CHECK(len == 5 && rx[1] == 0x41, "watchdog did not reset to digital: len %d id %02x", len, rx[1]);
}

/* --- memory card ------------------------------------------------------------- */

static void card_with_pattern(MemoryCard* c) {
    memset(c, 0, sizeof(*c));
    c->present = true;
    for (uint32_t i = 0; i < MEMCARD_SIZE; i++) c->data[i] = (uint8_t)(i * 7 + (i >> 7));
}

static void test_memcard(void) {
    fresh();
    sio_set_controller_connected(g_sio, false);
    card_with_pattern(&g_sio->card_slot1);
    uint8_t tx[160], rx[160];

    /* :2352-2368 read sector 0x123. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x52; tx[4] = 0x01; tx[5] = 0x23;
    int len = packet(1, tx, 140, rx);
    CHECK(len == 140, "read length %d", len);
    CHECK(rx[2] == 0x5A && rx[3] == 0x5D, "read ID %02x %02x", rx[2], rx[3]);
    CHECK(rx[6] == 0x5C && rx[7] == 0x5D, "read ack %02x %02x", rx[6], rx[7]);
    CHECK(rx[8] == 0x01 && rx[9] == 0x23, "confirmed address %02x%02x", rx[8], rx[9]);
    uint8_t chk = 0x01 ^ 0x23;
    int data_ok = 1;
    for (int i = 0; i < 128; i++) {
        chk ^= rx[10 + i];
        if (rx[10 + i] != g_sio->card_slot1.data[0x123 * 128 + i]) data_ok = 0;
    }
    CHECK(data_ok, "sector data differs");
    CHECK(rx[138] == chk, "checksum %02x, want %02x", rx[138], chk);
    CHECK(rx[139] == 0x47, "end byte %02x", rx[139]);

    /* :2418-2422: FLAG 08h at power-up, still 08h after a read. */
    CHECK(rx[1] == 0x08, "FLAG at power-up %02x", rx[1]);
    len = packet(1, tx, 140, rx);
    CHECK(rx[1] == 0x08, "a read cleared FLAG bit 3: %02x", rx[1]);

    /* :2370-2374 invalid sector: FFFFh confirmed, then abort. */
    tx[4] = 0x04; tx[5] = 0x00;
    len = packet(1, tx, 140, rx);
    CHECK(rx[8] == 0xFF && rx[9] == 0xFF, "invalid sector confirmed %02x%02x", rx[8], rx[9]);
    CHECK(len <= 10, "invalid sector kept transferring (%d bytes)", len);

    /* :2377-2390 write sector 3Fh, good checksum -> 47h, data stored. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x57; tx[4] = 0x00; tx[5] = 0x3F;
    chk = 0x00 ^ 0x3F;
    for (int i = 0; i < 128; i++) { tx[6 + i] = (uint8_t)(0xA0 + i); chk ^= tx[6 + i]; }
    tx[134] = chk;
    len = packet(1, tx, 138, rx);
    CHECK(len == 138, "write length %d", len);
    CHECK(rx[135] == 0x5C && rx[136] == 0x5D && rx[137] == 0x47, "write tail %02x %02x %02x",
          rx[135], rx[136], rx[137]);
    CHECK(memcmp(&g_sio->card_slot1.data[0x3F * 128], &tx[6], 128) == 0, "written data not stored");
    CHECK(g_sio->card_slot1.dirty, "write did not mark the card dirty");

    /* :2420-2422 the write cleared FLAG bit 3. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x52;
    packet(1, tx, 140, rx);
    CHECK(rx[1] == 0x00, "FLAG after a write %02x", rx[1]);

    /* Bad checksum -> 4Eh. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x57; tx[5] = 0x40; tx[134] = 0x55;
    packet(1, tx, 138, rx);
    CHECK(rx[137] == 0x4E, "bad checksum end byte %02x", rx[137]);

    /* Bad sector -> FFh. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x57; tx[4] = 0x04; tx[5] = 0x00;
    tx[134] = 0x04;
    packet(1, tx, 138, rx);
    CHECK(rx[137] == 0xFF, "bad sector end byte %02x", rx[137]);

    /* :2393-2405 Get ID. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x53;
    len = packet(1, tx, 10, rx);
    CHECK(len == 10, "get ID length %d", len);
    CHECK(rx[2] == 0x5A && rx[3] == 0x5D && rx[4] == 0x5C && rx[5] == 0x5D &&
          rx[6] == 0x04 && rx[7] == 0x00 && rx[8] == 0x00 && rx[9] == 0x80,
          "get ID %02x %02x %02x %02x %02x %02x %02x %02x",
          rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], rx[8], rx[9]);

    /* :2413-2416 invalid command: aborts right after the command byte (or one
     * byte later). */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x41;
    len = packet(1, tx, 10, rx);
    CHECK(len <= 3, "invalid command kept transferring (%d bytes)", len);

    /* An empty slot answers nothing to 81h; slot 2 is a different card. */
    memset(tx, 0, sizeof(tx));
    tx[0] = 0x81; tx[1] = 0x52;
    len = packet(2, tx, 10, rx);
    CHECK(len == 1, "empty slot 2 answered (%d bytes)", len);
    card_with_pattern(&g_sio->card_slot2);
    g_sio->card_slot2.data[5] = 0xEE;
    tx[4] = 0; tx[5] = 0;
    len = packet(2, tx, 140, rx);
    CHECK(len == 140 && rx[10 + 5] == 0xEE, "slot 2 read (%d bytes)", len);
}

int main(void) {
    test_digital();
    test_analog();
    test_config();
    test_memcard();
    printf("sio_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
