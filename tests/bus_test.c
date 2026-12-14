/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * bus_test.c - unit test for the CPU bus (src/core/bus.c) and the interrupt
 * controller (src/core/bus_irq.c), against psx-spx:
 *   memorymap.md:3-13     KUSEG/KSEG0/KSEG1 mirror the same physical space;
 *                         the scratchpad has no KSEG1 mirror; BIOS at 1FC00000h
 *   memorymap.md:34-40    KSEG1 is the uncached physical view
 *   memorycontrol.md:152-190 with the usual RAM_SIZE (B88h) the 2 MB of RAM
 *                         mirror through the first 8 MB
 *   iomap.md              which device answers which I/O address
 *   interrupts.md:2-21    I_STAT write 0 clears, 1 keeps; I_MASK R/W; bits
 *                         11-15 always zero
 *   interrupts.md:26-31   I_STAT bits are set only on a false->true edge
 *   interrupts.md:37-47   (a known, pinned deviation: see test_irq)
 * The devices behind the I/O ports are stubs that record the last access, so
 * the test sees exactly what the bus forwarded.
 */
#include <stdio.h>
#include <string.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
LogLevel log_get_current_level(void) { return LOG_LEVEL_SILENT; }

#include "../src/core/bus.c"
#include "../src/core/bus_irq.c"
#include "../src/core/ram.c"

/* --- recording stubs ------------------------------------------------------ */

static const char* g_dev = "";   /* the device the last I/O access reached */
static uint32_t    g_dev_addr;   /* the address or offset it was given */
static uint32_t    g_dev_val;
#define HIT(name, a) (g_dev = (name), g_dev_addr = (uint32_t)(a))

uint16_t bios_load16(Bios* b, uint32_t off) { (void)b; return (uint16_t)(0xB000u | (off & 0xFFF)); }
uint32_t bios_load32(Bios* b, uint32_t off) { (void)b; return 0xB1050000u | off; }
uint32_t cdrom_dma_read_word(Cdrom* c) { (void)c; return 0; }
uint8_t  cdrom_read8(Cdrom* c, uint32_t a) { (void)c; HIT("cdrom", a); return 0x5A; }
void     cdrom_write8(Cdrom* c, uint32_t a, uint8_t v) { (void)c; HIT("cdrom", a); g_dev_val = v; }
static int g_exceptions;
void cpu_exception(Cpu* cpu, ExceptionCause cause) { (void)cpu; (void)cause; g_exceptions++; }
void debugger_check_read_watchpoint(Debugger* d, struct Cpu* c, uint32_t a, uint32_t s) { (void)d; (void)c; (void)a; (void)s; }
void debugger_check_write_watchpoint(Debugger* d, struct Cpu* c, uint32_t a, uint32_t s) { (void)d; (void)c; (void)a; (void)s; }
void dma_channel_done(DmaChannel* ch) { (void)ch; }
bool dma_channel_is_active(DmaChannel* ch) { (void)ch; return false; }
void dma_flag_bus_error(Dma* d) { (void)d; }
uint32_t dma_read(Dma* d, uint32_t off) { (void)d; HIT("dma", off); return 0xD0000000u | off; }
void dma_update_irq(Dma* d) { (void)d; }
bool dma_write(Dma* d, uint32_t off, uint32_t v) { (void)d; HIT("dma", off); g_dev_val = v; return false; }
void dma_writeback(Dma* d, uint32_t c, uint32_t n, uint32_t r) { (void)d; (void)c; (void)n; (void)r; }
void dma_writeback_begin(uint32_t c) { (void)c; }
void dma_writeback_list(Dma* d, uint32_t c, uint32_t m) { (void)d; (void)c; (void)m; }
void eventq_schedule(struct Interconnect* s, EventQueueType e, uint32_t c) { (void)s; (void)e; (void)c; }
void frame_events_record(FrameEventType t, uint32_t d) { (void)t; (void)d; }
void gpu_gp0(Gpu* g, uint32_t v) { (void)g; HIT("gp0", 0); g_dev_val = v; }
void gpu_gp1(Gpu* g, uint32_t v) { (void)g; HIT("gp1", 4); g_dev_val = v; }
uint32_t gpu_read_data(Gpu* g) { (void)g; HIT("gpuread", 0); return 0x6E6E6E6Eu; }
uint32_t gpu_read_status(Gpu* g) { (void)g; HIT("gpustat", 4); return 0x1C000000u; }
void interconnect_tty_char(Interconnect* i, char ch, bool d) { (void)i; (void)ch; (void)d; }
void lua_debug_notify(const char* e) { (void)e; }
void mdec_dma_in(Mdec* m, uint32_t w) { (void)m; (void)w; }
uint32_t mdec_dma_out(Mdec* m) { (void)m; return 0; }
void mdec_execute(Mdec* m) { (void)m; }
bool mdec_input_has_space(const Mdec* m) { (void)m; return true; }
bool mdec_output_has_data(const Mdec* m) { (void)m; return false; }
uint32_t mdec_read(Mdec* m, uint32_t a) { (void)m; HIT("mdec", a); return 0x3EC00000u; }
void mdec_write(Mdec* m, uint32_t a, uint32_t v) { (void)m; HIT("mdec", a); g_dev_val = v; }
uint16_t sio_read16(Sio* s, uint32_t off) { (void)s; HIT("sio", off); return 0x5100; }
uint32_t sio_read32(Sio* s, uint32_t off) { (void)s; HIT("sio", off); return 0x51000000u; }
uint8_t  sio_read8(Sio* s, uint32_t off) { (void)s; HIT("sio", off); return 0x51; }
void sio_write16(Sio* s, uint32_t off, uint16_t v) { (void)s; HIT("sio", off); g_dev_val = v; }
void sio_write32(Sio* s, uint32_t off, uint32_t v) { (void)s; HIT("sio", off); g_dev_val = v; }
void sio_write8(Sio* s, uint32_t off, uint8_t v) { (void)s; HIT("sio", off); g_dev_val = v; }
void spu_dma_read_halfwords(Spu* s, struct Interconnect* i, uint16_t* d, int n) { (void)s; (void)i; (void)d; (void)n; }
void spu_dma_write_halfwords(Spu* s, struct Interconnect* i, const uint16_t* d, int n) { (void)s; (void)i; (void)d; (void)n; }
uint16_t spu_read16(struct Interconnect* i, uint32_t a) { (void)i; HIT("spu", a); return 0x5B00; }
uint32_t spu_read32(struct Interconnect* i, uint32_t a) { (void)i; HIT("spu", a); return 0x5B005B00u; }
void spu_write16(struct Interconnect* i, uint32_t a, uint16_t v) { (void)i; HIT("spu", a); g_dev_val = v; }
void spu_write32(struct Interconnect* i, uint32_t a, uint32_t v) { (void)i; HIT("spu", a); g_dev_val = v; }
void spu_write8(struct Interconnect* i, uint32_t a, uint8_t v) { (void)i; HIT("spu", a); g_dev_val = v; }
static int g_timer_idx;
uint16_t timer_read16(Timers* t, int i, uint32_t off) { (void)t; g_timer_idx = i; HIT("timer", off); return 0x7100; }
uint32_t timer_read32(Timers* t, int i, uint32_t off) { (void)t; g_timer_idx = i; HIT("timer", off); return 0x7100; }
void timer_write16(Timers* t, int i, uint32_t off, uint16_t v) { (void)t; g_timer_idx = i; HIT("timer", off); g_dev_val = v; }
void timer_write32(Timers* t, int i, uint32_t off, uint32_t v) { (void)t; g_timer_idx = i; HIT("timer", off); g_dev_val = v; }

/* --- harness ---------------------------------------------------------------- */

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
static Ram          g_ram;

static Interconnect* fresh(void) {
    memset(&g_inter, 0, sizeof(g_inter));
    ram_init(&g_ram);
    g_inter.ram = &g_ram;
    bus_hw_tables_init();
    g_exceptions = 0;
    return &g_inter;
}

static int dev_is(const char* name) { return strcmp(g_dev, name) == 0; }

/* --- memory map ---------------------------------------------------------------- */

static void test_memory_map(void) {
    Interconnect* in = fresh();

    /* memorymap.md:5 and :34-40: one physical RAM under KUSEG, KSEG0, KSEG1. */
    interconnect_store32(in, 0x00001000, 0xCAFEF00D);
    CHECK(interconnect_load32(in, 0x80001000) == 0xCAFEF00D, "KSEG0 mirror of RAM");
    CHECK(interconnect_load32(in, 0xA0001000) == 0xCAFEF00D, "KSEG1 mirror of RAM");

    /* memorycontrol.md:152-190: 2 MB mirrored four times in the first 8 MB. */
    for (uint32_t m = 1; m < 4; m++)
        CHECK(interconnect_load32(in, 0x80001000 + m * 0x200000) == 0xCAFEF00D,
              "RAM mirror %u MB", m * 2);
    interconnect_store32(in, 0xA07FFFFC, 0x11223344);
    CHECK(interconnect_load32(in, 0x801FFFFC) == 0x11223344, "store through the last mirror");

    /* Little-endian halves and bytes of the same word. */
    CHECK(interconnect_load16(in, 0x80001000) == 0xF00D && interconnect_load16(in, 0x80001002) == 0xCAFE,
          "halfword order");
    CHECK(interconnect_load8(in, 0x80001000) == 0x0D && interconnect_load8(in, 0x80001003) == 0xCA,
          "byte order");
    interconnect_store8(in, 0x80001001, 0x99);
    interconnect_store16(in, 0x80001002, 0x7777);
    CHECK(interconnect_load32(in, 0x00001000) == 0x7777990D, "sub-word stores %08x",
          interconnect_load32(in, 0x00001000));

    /* memorymap.md:7: scratchpad in KUSEG/KSEG0, no KSEG1 mirror. */
    interconnect_store32(in, 0x1F800010, 0xABCD1234);
    CHECK(interconnect_load32(in, 0x9F800010) == 0xABCD1234, "scratchpad KSEG0");
    CHECK(in->scratchpad[0x10] == 0x34, "scratchpad backing store");
    CHECK(interconnect_load32(in, 0xBF800010) != 0xABCD1234, "scratchpad visible in KSEG1");
    CHECK(interconnect_load32(in, 0x00000010) != 0xABCD1234, "scratchpad aliases RAM");

    /* memorymap.md:11: BIOS at 1FC00000h in all three segments. */
    CHECK(interconnect_load32(in, 0xBFC00100) == (0xB1050000u | 0x100), "BIOS KSEG1");
    CHECK(interconnect_load32(in, 0x9FC00100) == (0xB1050000u | 0x100), "BIOS KSEG0");
    CHECK(interconnect_load32(in, 0x1FC00100) == (0xB1050000u | 0x100), "BIOS KUSEG");
    CHECK(interconnect_load32(in, 0xBFC7FFFC) == (0xB1050000u | 0x7FFFC), "BIOS last word");

}

/* --- I/O routing, iomap.md ---------------------------------------------------- */

static void test_io_routing(void) {
    Interconnect* in = fresh();

    (void)interconnect_load32(in, 0x1F801044);   /* JOY_STAT */
    CHECK(dev_is("sio") && g_dev_addr == 4, "JOY_STAT -> %s+%x", g_dev, g_dev_addr);
    (void)interconnect_load16(in, 0x1F80105E);   /* SIO_BAUD */
    CHECK(dev_is("sio"), "SIO_BAUD -> %s", g_dev);

    (void)interconnect_load32(in, 0x1F8010F0);   /* DPCR */
    CHECK(dev_is("dma") && g_dev_addr == 0x70, "DPCR -> %s+%x", g_dev, g_dev_addr);
    (void)interconnect_load32(in, 0x1F8010A8);   /* DMA2 CHCR */
    CHECK(dev_is("dma") && g_dev_addr == 0x28, "D2_CHCR -> %s+%x", g_dev, g_dev_addr);

    (void)interconnect_load16(in, 0x1F801124);   /* T2 mode */
    CHECK(dev_is("timer") && g_timer_idx == 2 && g_dev_addr == 4, "T2_MODE -> %s[%d]+%x",
          g_dev, g_timer_idx, g_dev_addr);
    interconnect_store16(in, 0x1F801118, 0x1234);
    CHECK(dev_is("timer") && g_timer_idx == 1 && g_dev_addr == 8 && g_dev_val == 0x1234,
          "T1_TARGET write");

    (void)interconnect_load8(in, 0x1F801803);
    CHECK(dev_is("cdrom") && (g_dev_addr & 3) == 3, "CDROM port 3 -> %s+%x", g_dev, g_dev_addr);

    CHECK(interconnect_load32(in, 0x1F801814) == 0x1C000000u && dev_is("gpustat"), "GPUSTAT");
    CHECK(interconnect_load32(in, 0x1F801810) == 0x6E6E6E6Eu && dev_is("gpuread"), "GPUREAD");
    interconnect_store32(in, 0x1F801810, 0x02000000);
    CHECK(dev_is("gp0") && g_dev_val == 0x02000000, "GP0 write");
    interconnect_store32(in, 0x1F801814, 0x08000001);
    CHECK(dev_is("gp1") && g_dev_val == 0x08000001, "GP1 write");
    interconnect_store32(in, 0xBF801814, 0x03000000);
    CHECK(dev_is("gp1"), "GP1 through KSEG1");

    (void)interconnect_load32(in, 0x1F801824);
    CHECK(dev_is("mdec"), "MDEC status -> %s", g_dev);

    (void)interconnect_load16(in, 0x1F801DAA);   /* SPUCNT */
    CHECK(dev_is("spu") && (g_dev_addr & 0xFFF) == 0xDAA, "SPUCNT -> %s+%x", g_dev, g_dev_addr);
    (void)interconnect_load16(in, 0x1F801C00);   /* voice 0 volume */
    CHECK(dev_is("spu"), "SPU voice 0 -> %s", g_dev);
}

/* --- interrupt controller ------------------------------------------------------ */

static void test_irq(void) {
    Interconnect* in = fresh();

    /* :26-28 edge: a request sets the bit once. */
    interconnect_set_irq_line(in, 3, true);
    CHECK(interconnect_load32(in, 0x1F801070) == (1u << 3), "I_STAT after DMA edge");

    /* :5 write 0 clears, 1 keeps. */
    interconnect_set_irq_line(in, 0, true);
    interconnect_set_irq_line(in, 0, false);
    interconnect_store32(in, 0x1F801070, ~(1u << 3));
    CHECK(interconnect_load32(in, 0x1F801070) == 1u, "ack DMA keeps VBLANK: %03x",
          interconnect_load32(in, 0x1F801070));
    interconnect_store16(in, 0x1F801070, 0);
    CHECK(interconnect_load32(in, 0x1F801070) == 0, "16-bit ack of everything");

    /* KNOWN DEVIATION, pinned on purpose: on hardware a source that stays high
     * across the I_STAT ack raises no new edge (:37-47). bus_irq.c re-arms the
     * edge detector on the ack instead, so a device that requests again after
     * the ack is seen without dropping its line first. Every device here pulses
     * its line explicitly, so the difference is not observable from them; the
     * check is here so that changing it is a decision, not an accident. A
     * second request with I_STAT already latched changes nothing. */
    interconnect_set_irq_line(in, 7, true);
    interconnect_store32(in, 0x1F801070, 0);
    interconnect_set_irq_line(in, 7, true);
    CHECK(interconnect_load32(in, 0x1F801070) == (1u << 7), "re-request after ack: %03x",
          interconnect_load32(in, 0x1F801070));
    interconnect_set_irq_line(in, 7, true);
    CHECK(interconnect_load32(in, 0x1F801070) == (1u << 7), "level held: one bit");

    /* A falling edge alone sets nothing. */
    interconnect_store32(in, 0x1F801070, 0);
    interconnect_set_irq_line(in, 7, false);
    CHECK(interconnect_load32(in, 0x1F801070) == 0, "falling edge set I_STAT");

    /* :3, :19 I_MASK R/W, bits 11-15 zero. */
    interconnect_store32(in, 0x1F801074, 0xFFFFFFFF);
    CHECK(interconnect_load32(in, 0x1F801074) == 0x7FF, "I_MASK %08x", interconnect_load32(in, 0x1F801074));
    interconnect_store16(in, 0x1F801074, 0x000D);
    CHECK(interconnect_load16(in, 0x1F801074) == 0x000D, "I_MASK 16-bit");
    CHECK(interconnect_load8(in, 0x1F801074) == 0x0D, "I_MASK 8-bit");

    /* I_STAT can never be set by a write of 1 (write 1 = keep). */
    interconnect_store32(in, 0x1F801070, 0x7FF);
    CHECK(interconnect_load32(in, 0x1F801070) == 0, "writing 1 set an I_STAT bit");

    /* The CD-ROM path forces a fresh edge even while the line was high. */
    interconnect_set_irq_line(in, 2, true);
    interconnect_store32(in, 0x1F801070, 0);
    interconnect_trigger_cdrom_irq(in);
    CHECK(interconnect_load32(in, 0x1F801070) == (1u << 2), "CDROM re-trigger");
}

int main(void) {
    test_memory_map();
    test_io_routing();
    test_irq();
    printf("bus_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
