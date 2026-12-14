/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * timers_test.c - unit test for the root counters (src/core/timers.c) against
 * psx-spx timers.md:
 *   :14-22   COUNT is writable, reset to 0 by any MODE write and at the
 *            overflow condition (FFFFh, or the target with ZRET)
 *   :24-26   a COUNT written above the target runs to FFFFh and wraps once
 *            before the target is used
 *   :28-54   MODE bits: 0-9 read back as written; INTF (10) is active-low and
 *            set by a MODE write; EQUF (11) and OVFF (12) reset after reading
 *   :43-44   CMP and OVFL interrupts, CMP also without ZRET
 *   :55-58   one-shot suppresses further IRQs until a new MODE write, without
 *            touching the enable bits; with both conditions enabled only the
 *            first one fires
 *   :60-64   pulse: INTF stays 1; toggle: INTF inverts on each IRQ and the
 *            IRQ is raised on its 1->0 edge only
 *   :34-41   source and sync: counter 2's /8 prescaler, counter 2 sync modes
 *            0/3 stop and 1/2 free-run
 *   :74-76   with ZRET the counter counts up to the target and restarts
 * The machine's clock is a plain counter the test advances; the interrupt
 * controller is a stub that records requests the way bus_irq.c latches them.
 */
#include <stdio.h>
#include <string.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
LogLevel log_get_current_level(void) { return LOG_LEVEL_SILENT; }

#include "../src/core/timers.c"

static int g_irq_requests[16];
void interconnect_request_irq(Interconnect* inter, uint32_t irq_line, const char* source) {
    (void)source;
    if (irq_line < 16) g_irq_requests[irq_line]++;
    inter->irq_status |= 1u << irq_line;   /* latched until acknowledged */
}
static uint32_t g_sched_cycles[16];
void eventq_schedule(struct Interconnect* sys, EventQueueType event, uint32_t cycles) {
    (void)sys;
    if ((unsigned)event < 16) g_sched_cycles[event] = cycles;
}
double gpu_dotclock_hz(const Gpu* gpu) { (void)gpu; return 33868800.0 / 5.0; }
double gpu_hblank_hz(const Gpu* gpu)   { (void)gpu; return 33868800.0 / 2000.0; }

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

static Timers* fresh(void) {
    memset(&g_inter, 0, sizeof(g_inter));
    memset(g_irq_requests, 0, sizeof(g_irq_requests));
    g_inter.cpu_cycle_counter = 1000;
    timers_init(&g_inter.timers_state, &g_inter);
    timers_start(&g_inter.timers_state);
    return &g_inter.timers_state;
}
/* Advance the clock and let the timers see it, as a register access or the
 * scheduled event would. */
static void run(Timers* t, int i, uint32_t cycles) {
    g_inter.cpu_cycle_counter += cycles;
    timer_event_handler(t, i);
}
static void ack(int irq) { g_inter.irq_status &= ~(1u << irq); }

#define M_ZRET (1u << 3)
#define M_CMP  (1u << 4)
#define M_OVFL (1u << 5)
#define M_REPT (1u << 6)
#define M_LEVL (1u << 7)
#define M_INTF (1u << 10)
#define M_EQUF (1u << 11)
#define M_OVFF (1u << 12)

static void test_count_and_mode(void) {
    Timers* t = fresh();

    /* Counter 2 on the system clock counts one per cycle. */
    run(t, 2, 123);
    CHECK(timer_read16(t, 2, 0) == 123, "count %u", timer_read16(t, 2, 0));

    /* :19-22 a MODE write resets COUNT; :49 and sets INTF. */
    timer_write16(t, 2, 4, 0);
    CHECK(timer_read16(t, 2, 0) == 0, "MODE write did not reset COUNT");
    uint16_t m = timer_read16(t, 2, 4);
    CHECK(m & M_INTF, "INTF not set after a MODE write: %04x", m);

    /* :28-48: bits 0-9 read back as written (sync, ZRET, CMP, OVFL, REPT,
     * LEVL, source). */
    timer_write16(t, 1, 4, 0x03F9 & ~1u);   /* everything but sync enable */
    m = timer_read16(t, 1, 4);
    CHECK((m & 0x3FF) == (0x03F9 & ~1u), "MODE bits 0-9 read %03x, wrote %03x",
          m & 0x3FF, 0x03F9 & ~1u);
    timer_write16(t, 0, 4, 0x0100);
    CHECK((timer_read16(t, 0, 4) & 0x300) == 0x100, "clock source lost on read");

    /* COUNT is writable. */
    timer_write16(t, 2, 4, 0);
    timer_write16(t, 2, 0, 0x4000);
    CHECK(timer_read16(t, 2, 0) == 0x4000, "COUNT write");
    run(t, 2, 16);
    CHECK(timer_read16(t, 2, 0) == 0x4010, "COUNT after write %04x", timer_read16(t, 2, 0));

    /* :48 counter 2's prescaler. */
    timer_write16(t, 2, 4, 0x0200);
    run(t, 2, 80);
    CHECK(timer_read16(t, 2, 0) == 10, "/8 prescaler count %u", timer_read16(t, 2, 0));

    /* :39-41 counter 2 sync 0/3 stop, 1/2 free-run. */
    timer_write16(t, 2, 4, 0x0001);              /* sync on, mode 0 */
    run(t, 2, 50);
    CHECK(timer_read16(t, 2, 0) == 0, "counter 2 sync mode 0 should stop");
    timer_write16(t, 2, 4, 0x0001 | (3u << 1));  /* mode 3 */
    run(t, 2, 50);
    CHECK(timer_read16(t, 2, 0) == 0, "counter 2 sync mode 3 should stop");
    timer_write16(t, 2, 4, 0x0001 | (1u << 1));  /* mode 1 */
    run(t, 2, 50);
    CHECK(timer_read16(t, 2, 0) == 50, "counter 2 sync mode 1 should run: %u", timer_read16(t, 2, 0));

    /* TARGET reads back. */
    timer_write16(t, 2, 8, 0xBEEF);
    CHECK(timer_read16(t, 2, 8) == 0xBEEF, "TARGET");
}

static void test_target(void) {
    Timers* t = fresh();

    /* :74-76 ZRET: count up to the target and restart; EQUF set, reset by reading. */
    timer_write16(t, 2, 8, 100);
    timer_write16(t, 2, 4, M_ZRET | M_CMP | M_REPT);
    run(t, 2, 60);
    CHECK(timer_read16(t, 2, 0) == 60, "count %u", timer_read16(t, 2, 0));
    CHECK(g_irq_requests[TIMER2_IRQ] == 0, "IRQ before the target");
    run(t, 2, 60);
    CHECK(timer_read16(t, 2, 0) < 100, "counter did not restart: %u", timer_read16(t, 2, 0));
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "CMP IRQ count %d", g_irq_requests[TIMER2_IRQ]);
    uint16_t m = timer_read16(t, 2, 4);
    CHECK(m & M_EQUF, "EQUF not set: %04x", m);
    CHECK(!(m & M_OVFF), "OVFF set at the target");
    m = timer_read16(t, 2, 4);
    CHECK(!(m & M_EQUF), "EQUF not reset by the read: %04x", m);

    /* REPT: the next period raises it again once acknowledged. */
    ack(TIMER2_IRQ);
    run(t, 2, 100);
    CHECK(g_irq_requests[TIMER2_IRQ] == 2, "repeat CMP IRQ count %d", g_irq_requests[TIMER2_IRQ]);

    /* :43 CMP without ZRET: the IRQ comes at the target and the counter runs on. */
    t = fresh();
    timer_write16(t, 2, 8, 100);
    timer_write16(t, 2, 4, M_CMP | M_REPT);
    run(t, 2, 150);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "CMP without ZRET: IRQ count %d", g_irq_requests[TIMER2_IRQ]);
    CHECK(timer_read16(t, 2, 0) == 150, "CMP without ZRET reset the counter: %u", timer_read16(t, 2, 0));
    m = timer_read16(t, 2, 4);
    CHECK(m & M_EQUF, "EQUF without ZRET: %04x", m);

    /* :24-26 a COUNT above the target runs to FFFFh and wraps once first. */
    t = fresh();
    timer_write16(t, 2, 8, 100);
    timer_write16(t, 2, 4, M_ZRET);
    timer_write16(t, 2, 0, 200);
    run(t, 2, 10);
    CHECK(timer_read16(t, 2, 0) == 210, "count above target: %u (should run on)", timer_read16(t, 2, 0));
    run(t, 2, 0x10000 - 210);   /* now at the wrap */
    CHECK(timer_read16(t, 2, 0) == 0, "after the wrap %u", timer_read16(t, 2, 0));
    m = timer_read16(t, 2, 4);
    CHECK(m & M_OVFF, "OVFF on the wrap above target: %04x", m);
    run(t, 2, 150);
    CHECK(timer_read16(t, 2, 0) < 100, "target not used after the wrap: %u", timer_read16(t, 2, 0));
}

static void test_overflow_and_irq_modes(void) {
    Timers* t = fresh();

    /* OVFL: wrap at FFFFh, OVFF, IRQ. */
    timer_write16(t, 2, 4, M_OVFL | M_REPT);
    run(t, 2, 0x10000);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "OVFL IRQ count %d", g_irq_requests[TIMER2_IRQ]);
    uint16_t m = timer_read16(t, 2, 4);
    CHECK((m & M_OVFF) && !(m & M_EQUF), "OVFF/EQUF %04x", m);
    /* :60-61 pulse mode: INTF reads 1 again after the pulse. */
    CHECK(m & M_INTF, "pulse mode INTF %04x", m);

    /* :55-58 one-shot: one IRQ, then nothing until a MODE write; the enable
     * bits stay as written. */
    t = fresh();
    timer_write16(t, 2, 8, 50);
    timer_write16(t, 2, 4, M_ZRET | M_CMP);
    run(t, 2, 50);
    ack(TIMER2_IRQ);
    run(t, 2, 50);
    ack(TIMER2_IRQ);
    run(t, 2, 50);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "one-shot fired %d times", g_irq_requests[TIMER2_IRQ]);
    m = timer_read16(t, 2, 4);
    CHECK(m & M_CMP, "one-shot cleared the CMP enable bit: %04x", m);
    timer_write16(t, 2, 4, M_ZRET | M_CMP);
    run(t, 2, 50);
    CHECK(g_irq_requests[TIMER2_IRQ] == 2, "MODE write did not re-arm one-shot: %d", g_irq_requests[TIMER2_IRQ]);

    /* :57-58 one-shot with both conditions: only the first fires. */
    t = fresh();
    timer_write16(t, 2, 8, 100);
    timer_write16(t, 2, 4, M_CMP | M_OVFL);
    run(t, 2, 100);
    ack(TIMER2_IRQ);
    run(t, 2, 0x10000 - 100);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "one-shot CMP+OVFL fired %d times", g_irq_requests[TIMER2_IRQ]);

    /* :61-64 toggle + repeat: INTF inverts each time, IRQ on 1->0 only. */
    t = fresh();
    timer_write16(t, 2, 8, 10);
    timer_write16(t, 2, 4, M_ZRET | M_CMP | M_REPT | M_LEVL);
    CHECK(timer_read16(t, 2, 4) & M_INTF, "toggle: INTF not set by the MODE write");
    run(t, 2, 10);
    m = timer_read16(t, 2, 4);
    CHECK(!(m & M_INTF), "toggle: INTF after the 1st IRQ %04x", m);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "toggle: 1st edge (1->0) raised %d", g_irq_requests[TIMER2_IRQ]);
    ack(TIMER2_IRQ);
    run(t, 2, 10);
    m = timer_read16(t, 2, 4);
    CHECK(m & M_INTF, "toggle: INTF after the 2nd IRQ %04x", m);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "toggle: 0->1 raised an IRQ (%d)", g_irq_requests[TIMER2_IRQ]);
    run(t, 2, 10);
    CHECK(g_irq_requests[TIMER2_IRQ] == 2, "toggle: 3rd edge (1->0) raised %d", g_irq_requests[TIMER2_IRQ]);

    /* :62-63 toggle + one-shot: INTF stays 0 after the IRQ. */
    t = fresh();
    timer_write16(t, 2, 8, 10);
    timer_write16(t, 2, 4, M_ZRET | M_CMP | M_LEVL);
    run(t, 2, 10);
    ack(TIMER2_IRQ);
    run(t, 2, 30);
    m = timer_read16(t, 2, 4);
    CHECK(!(m & M_INTF) && g_irq_requests[TIMER2_IRQ] == 1, "toggle one-shot INTF %04x IRQs %d",
          m, g_irq_requests[TIMER2_IRQ]);

    /* A long gap crosses many periods in one catch-up: pulse+repeat with the
     * IRQ never acknowledged requests it once. */
    t = fresh();
    timer_write16(t, 2, 8, 7);
    timer_write16(t, 2, 4, M_ZRET | M_CMP | M_REPT);
    run(t, 2, 7 * 1000 + 3);
    CHECK(g_irq_requests[TIMER2_IRQ] == 1, "long gap requested %d times", g_irq_requests[TIMER2_IRQ]);
    CHECK(timer_read16(t, 2, 0) == 3, "long gap count %u", timer_read16(t, 2, 0));
}

static void test_sync_gates(void) {
    /* :33 counter 0/1 sync mode 0: pause while the gate is active. */
    Timers* t = fresh();
    timer_write16(t, 1, 4, 0x0001);
    run(t, 1, 10);
    timers_set_gate(t, 1, true);
    run(t, 1, 50);
    CHECK(timer_read16(t, 1, 0) == 10, "sync 0 did not pause: %u", timer_read16(t, 1, 0));
    timers_set_gate(t, 1, false);
    run(t, 1, 5);
    CHECK(timer_read16(t, 1, 0) == 15, "sync 0 did not resume: %u", timer_read16(t, 1, 0));

    /* :34 mode 1: reset at the gate. */
    t = fresh();
    timer_write16(t, 1, 4, 0x0001 | (1u << 1));
    run(t, 1, 40);
    timers_set_gate(t, 1, true);
    timers_set_gate(t, 1, false);
    run(t, 1, 3);
    CHECK(timer_read16(t, 1, 0) == 3, "sync 1 did not reset: %u", timer_read16(t, 1, 0));

    /* :35 mode 2: reset at the gate and pause outside it. */
    t = fresh();
    timer_write16(t, 1, 4, 0x0001 | (2u << 1));
    run(t, 1, 40);
    CHECK(timer_read16(t, 1, 0) == 0, "sync 2 ran outside the gate: %u", timer_read16(t, 1, 0));
    timers_set_gate(t, 1, true);
    run(t, 1, 7);
    CHECK(timer_read16(t, 1, 0) == 7, "sync 2 inside the gate: %u", timer_read16(t, 1, 0));

    /* :36 mode 3: paused until the gate occurs once, then free run. */
    t = fresh();
    timer_write16(t, 1, 4, 0x0001 | (3u << 1));
    run(t, 1, 40);
    CHECK(timer_read16(t, 1, 0) == 0, "sync 3 ran before the gate: %u", timer_read16(t, 1, 0));
    timers_set_gate(t, 1, true);
    timers_set_gate(t, 1, false);
    run(t, 1, 9);
    CHECK(timer_read16(t, 1, 0) >= 9, "sync 3 not free-running after the gate: %u", timer_read16(t, 1, 0));
}

int main(void) {
    test_count_and_mode();
    test_target();
    test_overflow_and_irq_modes();
    test_sync_gates();
    printf("timers_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
