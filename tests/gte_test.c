/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * gte_test.c - unit test for the GTE (src/gte/gte.c, src/gte/gte_ops.c)
 * against psx-spx geometrytransformationenginegte.md. Every expected value
 * comes from the formulas printed there, computed here by an independent
 * model (ref_*), never by calling back into the code under test:
 *   :64-81   data register widths: S16 read sign-expanded, U16 zero-expanded
 *   :117-118 RT33/L33/LB3 read sign-expanded
 *   :155-159 H reads back sign-expanded (the hardware bug), RTPS uses it unsigned
 *   :182-189 SXYP moves the FIFO on write, SXY2 does not
 *   :231-257 IRGB expands to IR1-3, ORGB collapses and saturates, read-only
 *   :258-262 LZCR: leading zeroes or ones, range 1..32
 *   :276-311 FLAG bits, bit 31 = OR of 30..23 and 18..13, bits 0-11 zero,
 *            reset at the start of every command; 32-bit writes to 16-bit
 *            registers do not saturate
 *   :408-437 RTPS/RTPT, divide overflow, IR3 flag as if lm=0
 *   :439-441 NCLIP, :449-461 AVSZ3/AVSZ4
 *   :467-491 MVMVA, including the FC bug and the mx=3 garbage matrix
 *   :492-511 SQR, OP
 *   :548-576 DPCS, INTPL, GPF, GPL; :592-600 color FIFO = MAC/16 saturated
 *   :610-655 the UNR division, rebuilt from its pseudo-code
 *   :314-352 cycle counts per command
 */
#include <stdio.h>
#include <string.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
LogLevel log_get_current_level(void) { return LOG_LEVEL_SILENT; }
void lua_debug_notify(const char* event_name) { (void)event_name; }

#include "../src/gte/gte.c"
#include "../src/gte/gte_ops.c"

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

/* --- the reference model ------------------------------------------------- */

/* :638-654, typed out from the document. */
static const uint8_t k_ref_unr[257] = {
    0xFF,0xFD,0xFB,0xF9,0xF7,0xF5,0xF3,0xF1,0xEF,0xEE,0xEC,0xEA,0xE8,0xE6,0xE4,0xE3,
    0xE1,0xDF,0xDD,0xDC,0xDA,0xD8,0xD6,0xD5,0xD3,0xD1,0xD0,0xCE,0xCD,0xCB,0xC9,0xC8,
    0xC6,0xC5,0xC3,0xC1,0xC0,0xBE,0xBD,0xBB,0xBA,0xB8,0xB7,0xB5,0xB4,0xB2,0xB1,0xB0,
    0xAE,0xAD,0xAB,0xAA,0xA9,0xA7,0xA6,0xA4,0xA3,0xA2,0xA0,0x9F,0x9E,0x9C,0x9B,0x9A,
    0x99,0x97,0x96,0x95,0x94,0x92,0x91,0x90,0x8F,0x8D,0x8C,0x8B,0x8A,0x89,0x87,0x86,
    0x85,0x84,0x83,0x82,0x81,0x7F,0x7E,0x7D,0x7C,0x7B,0x7A,0x79,0x78,0x77,0x75,0x74,
    0x73,0x72,0x71,0x70,0x6F,0x6E,0x6D,0x6C,0x6B,0x6A,0x69,0x68,0x67,0x66,0x65,0x64,
    0x63,0x62,0x61,0x60,0x5F,0x5E,0x5D,0x5D,0x5C,0x5B,0x5A,0x59,0x58,0x57,0x56,0x55,
    0x54,0x53,0x53,0x52,0x51,0x50,0x4F,0x4E,0x4D,0x4D,0x4C,0x4B,0x4A,0x49,0x48,0x48,
    0x47,0x46,0x45,0x44,0x43,0x43,0x42,0x41,0x40,0x3F,0x3F,0x3E,0x3D,0x3C,0x3C,0x3B,
    0x3A,0x39,0x39,0x38,0x37,0x36,0x36,0x35,0x34,0x33,0x33,0x32,0x31,0x31,0x30,0x2F,
    0x2E,0x2E,0x2D,0x2C,0x2C,0x2B,0x2A,0x2A,0x29,0x28,0x28,0x27,0x26,0x26,0x25,0x24,
    0x24,0x23,0x22,0x22,0x21,0x20,0x20,0x1F,0x1E,0x1E,0x1D,0x1D,0x1C,0x1B,0x1B,0x1A,
    0x19,0x19,0x18,0x18,0x17,0x16,0x16,0x15,0x15,0x14,0x14,0x13,0x12,0x12,0x11,0x11,
    0x10,0x0F,0x0F,0x0E,0x0E,0x0D,0x0D,0x0C,0x0C,0x0B,0x0A,0x0A,0x09,0x09,0x08,0x08,
    0x07,0x07,0x06,0x06,0x05,0x05,0x04,0x04,0x03,0x03,0x02,0x02,0x01,0x01,0x00,0x00,
    0x00
};

/* :626-634. Returns n, sets *ovf when the overflow branch is taken. */
static uint32_t ref_divide(uint32_t h, uint32_t sz3, int* ovf) {
    *ovf = 0;
    if (h < sz3 * 2) {
        int z = 0;
        while (z < 16 && !(sz3 & (0x8000u >> z))) z++;
        uint64_t n = (uint64_t)h << z;
        uint64_t d = (uint64_t)sz3 << z;
        uint64_t u = k_ref_unr[(d - 0x7FC0) >> 7] + 0x101;
        d = (0x2000080 - d * u) >> 8;
        d = (0x0000080 + d * u) >> 8;
        n = (n * d + 0x8000) >> 16;
        return n > 0x1FFFF ? 0x1FFFF : (uint32_t)n;
    }
    *ovf = 1;
    return 0x1FFFF;
}

static int32_t clampi(int64_t v, int64_t lo, int64_t hi) {
    return (int32_t)(v < lo ? lo : v > hi ? hi : v);
}

/* --- helpers -------------------------------------------------------------- */

#define FLAG(g) ((uint32_t)gte_read_control_register((g), 31))
#define D(g, r) gte_read_data_register((g), (r))
#define WD(g, r, v) gte_write_data_register((g), (r), (int32_t)(v))
#define WC(g, r, v) gte_write_control_register((g), (r), (int32_t)(v))

static uint32_t xy(int16_t x, int16_t y) { return (uint16_t)x | ((uint32_t)(uint16_t)y << 16); }

/* Opcode words built from the field layout at :44-62. */
static uint32_t op(uint32_t cmd, int sf, int lm) {
    return cmd | ((uint32_t)sf << 19) | ((uint32_t)lm << 10);
}
static uint32_t mvmva(int sf, int mx, int v, int cv, int lm) {
    return 0x12 | ((uint32_t)sf << 19) | ((uint32_t)mx << 17) | ((uint32_t)v << 15)
                | ((uint32_t)cv << 13) | ((uint32_t)lm << 10);
}

static void set_identity_rt(Gte* g) {
    WC(g, 0, xy(0x1000, 0));   /* RT11, RT12 */
    WC(g, 1, xy(0, 0));        /* RT13, RT21 */
    WC(g, 2, xy(0x1000, 0));   /* RT22, RT23 */
    WC(g, 3, xy(0, 0));        /* RT31, RT32 */
    WC(g, 4, 0x1000);          /* RT33 */
}

/* --- register file ---------------------------------------------------------- */

static void test_registers(void) {
    Gte g; gte_init(&g);

    /* :307-311: 12008900h written to a signed 16-bit register reads FFFF8900h,
     * and sets no flag. */
    WD(&g, 1, 0x12008900);
    CHECK((uint32_t)D(&g, 1) == 0xFFFF8900u, "VZ0 read %08x", (uint32_t)D(&g, 1));
    WD(&g, 9, 0x12008900);
    CHECK((uint32_t)D(&g, 9) == 0xFFFF8900u, "IR1 read %08x", (uint32_t)D(&g, 9));
    CHECK(FLAG(&g) == 0, "register write raised FLAG %08x", FLAG(&g));

    /* :64-81: OTZ and SZn are U16, zero-expanded. */
    WD(&g, 7, 0xFFFF8000);
    CHECK((uint32_t)D(&g, 7) == 0x8000u, "OTZ read %08x", (uint32_t)D(&g, 7));
    WD(&g, 16, 0x1234ABCD);
    CHECK((uint32_t)D(&g, 16) == 0xABCDu, "SZ0 read %08x", (uint32_t)D(&g, 16));

    /* :182-189: SXYP moves SXY2/SXY1 down; reading SXYP returns SXY2; a write
     * to SXY2 moves nothing. */
    WD(&g, 12, 0x00010001); WD(&g, 13, 0x00020002); WD(&g, 14, 0x00030003);
    WD(&g, 15, 0x00040004);
    CHECK((uint32_t)D(&g, 12) == 0x00020002u && (uint32_t)D(&g, 13) == 0x00030003u
          && (uint32_t)D(&g, 14) == 0x00040004u, "SXYP did not move the FIFO");
    CHECK((uint32_t)D(&g, 15) == 0x00040004u, "SXYP read %08x", (uint32_t)D(&g, 15));
    WD(&g, 14, 0x00050005);
    CHECK((uint32_t)D(&g, 13) == 0x00030003u, "SXY2 write moved the FIFO");

    /* :231-243: IRGB 5:5:5 times 80h into IR1..IR3. */
    WD(&g, 28, 0x7FFF);
    CHECK(D(&g, 9) == 0xF80 && D(&g, 10) == 0xF80 && D(&g, 11) == 0xF80,
          "IRGB 7FFF -> IR %d %d %d", D(&g, 9), D(&g, 10), D(&g, 11));
    WD(&g, 28, 0x0421);   /* R=1 G=1 B=1 */
    CHECK(D(&g, 9) == 0x80 && D(&g, 10) == 0x80 && D(&g, 11) == 0x80, "IRGB 0421h");

    /* :244-257: ORGB = IR/80h saturated to 0..1Fh, negative to 0, no flag;
     * read-only; IRGB reads the same mirror. */
    WD(&g, 9, -5); WD(&g, 10, 0x7FFF); WD(&g, 11, 0x0280);
    uint32_t orgb = (uint32_t)D(&g, 29);
    CHECK(orgb == ((0u) | (0x1Fu << 5) | (5u << 10)), "ORGB %04x", orgb);
    CHECK((uint32_t)D(&g, 28) == orgb, "IRGB read %04x, ORGB %04x", (uint32_t)D(&g, 28), orgb);
    WD(&g, 29, 0);
    CHECK((uint32_t)D(&g, 29) == orgb, "ORGB was writable");
    CHECK(FLAG(&g) == 0, "ORGB saturation raised FLAG");

    /* :258-262: LZCR. */
    static const struct { uint32_t s, r; } lz[] = {
        { 0x00000000u, 32 }, { 0xFFFFFFFFu, 32 }, { 0x00000001u, 31 },
        { 0x80000000u, 1 },  { 0x7FFFFFFFu, 1 },  { 0x00FF0000u, 8 },
        { 0xFF00FFFFu, 8 },  { 0xFFFFFFFEu, 31 },
    };
    for (size_t i = 0; i < sizeof(lz) / sizeof(lz[0]); i++) {
        WD(&g, 30, lz[i].s);
        CHECK((uint32_t)D(&g, 31) == lz[i].r, "LZCR(%08x) = %u, want %u",
              lz[i].s, (uint32_t)D(&g, 31), lz[i].r);
    }
    uint32_t lzcr = (uint32_t)D(&g, 31);
    WD(&g, 31, 5);
    CHECK((uint32_t)D(&g, 31) == lzcr, "LZCR was writable");

    /* :198-211: RES1 is read/write and mirrors nothing. */
    WD(&g, 22, 0x11111111); WD(&g, 23, 0xCAFEBABE);
    CHECK((uint32_t)D(&g, 23) == 0xCAFEBABEu && (uint32_t)D(&g, 22) == 0x11111111u, "RES1");

    /* :117-118: RT33, L33, LB3 sign-expanded. */
    WC(&g, 4, 0x0000F000); WC(&g, 12, 0x00008001); WC(&g, 20, 0x0001FFFF);
    CHECK((uint32_t)gte_read_control_register(&g, 4) == 0xFFFFF000u, "RT33");
    CHECK((uint32_t)gte_read_control_register(&g, 12) == 0xFFFF8001u, "L33");
    CHECK((uint32_t)gte_read_control_register(&g, 20) == 0xFFFFFFFFu, "LB3");

    /* :155-159: H reads back sign-expanded. */
    WC(&g, 26, 0x0000C000);
    CHECK((uint32_t)gte_read_control_register(&g, 26) == 0xFFFFC000u, "H read %08x",
          (uint32_t)gte_read_control_register(&g, 26));

    /* :276-306: bits 0-11 read zero; bit 31 = OR of 30..23 and 18..13. */
    WC(&g, 31, 0x00000FFF);
    CHECK(FLAG(&g) == 0, "FLAG low bits %08x", FLAG(&g));
    WC(&g, 31, 1u << 12);
    CHECK(FLAG(&g) == (1u << 12), "FLAG.12 alone set bit 31: %08x", FLAG(&g));
    WC(&g, 31, 1u << 19);
    CHECK(FLAG(&g) == (1u << 19), "FLAG.19 alone set bit 31: %08x", FLAG(&g));
    WC(&g, 31, 1u << 17);
    CHECK(FLAG(&g) == ((1u << 17) | (1u << 31)), "FLAG.17 %08x", FLAG(&g));
    WC(&g, 31, 1u << 23);
    CHECK(FLAG(&g) == ((1u << 23) | (1u << 31)), "FLAG.23 %08x", FLAG(&g));
    WC(&g, 31, 1u << 13);
    CHECK(FLAG(&g) == ((1u << 13) | (1u << 31)), "FLAG.13 %08x", FLAG(&g));
}

/* --- RTPS / RTPT ------------------------------------------------------------ */

static void test_rtps(void) {
    Gte g; gte_init(&g);
    set_identity_rt(&g);
    WC(&g, 5, 0); WC(&g, 6, 0); WC(&g, 7, 1000);   /* TR */
    WC(&g, 24, 160 << 16); WC(&g, 25, 120 << 16);   /* OFX, OFY */
    WC(&g, 26, 1000);                              /* H */
    WC(&g, 27, -0x80); WC(&g, 28, 0x01000000);     /* DQA, DQB */
    WD(&g, 0, xy(100, -50)); WD(&g, 1, 0);
    WD(&g, 12, 0x11111111); WD(&g, 13, 0x22222222); WD(&g, 14, 0x33333333);
    WD(&g, 16, 1); WD(&g, 17, 2); WD(&g, 18, 3); WD(&g, 19, 4);
    WC(&g, 31, 1u << 30);   /* must be cleared by the command, :303-304 */

    uint32_t cyc = gte_execute_instruction(&g, op(0x01, 1, 0));
    CHECK(cyc == 15, "RTPS cycles %u", cyc);

    int ovf = 0;
    uint32_t n = ref_divide(1000, 1000, &ovf);
    int32_t want_sx = (int32_t)(((int64_t)n * 100 + (160 << 16)) >> 16);
    int32_t want_sy = (int32_t)(((int64_t)n * -50 + (120 << 16)) >> 16);
    int64_t mac0_dq = (int64_t)n * -0x80 + 0x01000000;
    int32_t want_ir0 = clampi(mac0_dq >> 12, 0, 0x1000);

    CHECK(D(&g, 9) == 100 && D(&g, 10) == -50 && D(&g, 11) == 1000,
          "RTPS IR %d %d %d", D(&g, 9), D(&g, 10), D(&g, 11));
    CHECK(D(&g, 25) == 100 && D(&g, 26) == -50 && D(&g, 27) == 1000, "RTPS MAC1-3");
    CHECK((uint32_t)D(&g, 19) == 1000u && D(&g, 16) == 2 && D(&g, 17) == 3 && D(&g, 18) == 4,
          "SZ FIFO %d %d %d %d", D(&g, 16), D(&g, 17), D(&g, 18), D(&g, 19));
    CHECK((uint32_t)D(&g, 12) == 0x22222222u && (uint32_t)D(&g, 13) == 0x33333333u,
          "SXY FIFO not moved down");
    CHECK((int16_t)D(&g, 14) == want_sx && (int16_t)(D(&g, 14) >> 16) == want_sy,
          "SXY2 (%d,%d), want (%d,%d)", (int16_t)D(&g, 14), (int16_t)(D(&g, 14) >> 16),
          want_sx, want_sy);
    CHECK(D(&g, 24) == (int32_t)mac0_dq, "MAC0 %d, want %lld", D(&g, 24), (long long)mac0_dq);
    CHECK(D(&g, 8) == want_ir0, "IR0 %d, want %d", D(&g, 8), want_ir0);
    CHECK(FLAG(&g) == 0, "RTPS FLAG %08x (should have been reset)", FLAG(&g));

    /* The UNR division over a spread of H and SZ3, through RTPS itself. */
    static const uint16_t hs[] = { 1, 200, 640, 1000, 0x7FFF, 0xFFFF };
    static const uint16_t zs[] = { 1, 3, 255, 0x400, 0x1234, 0x7FFF, 0x8000, 0xFFFF };
    int div_bad = 0;
    for (size_t i = 0; i < sizeof(hs) / sizeof(hs[0]); i++) {
        for (size_t j = 0; j < sizeof(zs) / sizeof(zs[0]); j++) {
            uint32_t want = ref_divide(hs[i], zs[j], &ovf);
            /* IR1 = 10h, OFX = 0: SX2 = (n * 10h) >> 16, so four bits of the
             * quotient's top end show, and FLAG.17 shows the overflow branch. */
            gte_init(&g);
            set_identity_rt(&g);
            WC(&g, 7, zs[j]); WC(&g, 26, hs[i]);
            WD(&g, 0, xy(0x10, 0)); WD(&g, 1, 0);
            gte_execute_instruction(&g, op(0x01, 1, 0));
            int32_t want_x = clampi(((int64_t)want * 0x10) >> 16, -0x400, 0x3FF);
            int got_ovf = (FLAG(&g) >> 17) & 1;
            if ((int16_t)D(&g, 14) != want_x || got_ovf != ovf) {
                div_bad++;
                printf("  H=%u SZ3=%u: SX2 %d want %d, ovf %d want %d\n", hs[i], zs[j],
                       (int16_t)D(&g, 14), want_x, got_ovf, ovf);
            }
        }
    }
    CHECK(div_bad == 0, "%d division cases differ from the UNR pseudo-code", div_bad);

    /* :417-422: SZ3 <= H/2 overflows: n = 1FFFFh, FLAG.17 and FLAG.31. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, 400); WC(&g, 26, 1000);
    WD(&g, 0, xy(0, 0)); WD(&g, 1, 0);
    gte_execute_instruction(&g, op(0x01, 1, 0));
    CHECK((FLAG(&g) & ((1u << 17) | (1u << 31))) == ((1u << 17) | (1u << 31)),
          "divide overflow FLAG %08x", FLAG(&g));

    /* Behind the camera: SZ3 saturates to 0, FLAG.18, and the divide overflows. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, -50); WC(&g, 26, 100);
    gte_execute_instruction(&g, op(0x01, 1, 0));
    CHECK(D(&g, 19) == 0, "SZ3 %d for negative Z", D(&g, 19));
    CHECK(FLAG(&g) & (1u << 18), "SZ3 saturation FLAG.18 missing: %08x", FLAG(&g));
    CHECK(FLAG(&g) & (1u << 17), "negative Z did not overflow the division");

    /* SX2/SY2 saturate to -400h..3FFh with FLAG.14/13. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, 1000); WC(&g, 26, 1000);
    WD(&g, 0, xy(3000, -3000)); WD(&g, 1, 0);
    gte_execute_instruction(&g, op(0x01, 1, 0));
    CHECK((int16_t)D(&g, 14) == 0x3FF && (int16_t)(D(&g, 14) >> 16) == -0x400,
          "SX2/SY2 saturation (%d,%d)", (int16_t)D(&g, 14), (int16_t)(D(&g, 14) >> 16));
    CHECK((FLAG(&g) & ((1u << 14) | (1u << 13))) == ((1u << 14) | (1u << 13)),
          "FLAG.14/13 %08x", FLAG(&g));

    /* :433-437: sf=0, lm=1: IR3 is clamped from MAC3 per lm, but FLAG.22 only
     * looks at MAC3 SAR 12. MAC3 = 36864 -> IR3 = 7FFFh, MAC3>>12 = 9, no flag. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, 0); WC(&g, 26, 1);
    WD(&g, 0, 0); WD(&g, 1, 0);
    WC(&g, 7, 9);   /* MAC3 = TRZ*1000h = 36864 with sf=0 */
    gte_execute_instruction(&g, op(0x01, 0, 1));
    CHECK(D(&g, 27) == 36864, "MAC3 %d", D(&g, 27));
    CHECK(D(&g, 11) == 0x7FFF, "IR3 %d, want clamp to 7FFFh", D(&g, 11));
    CHECK(!(FLAG(&g) & (1u << 22)), "FLAG.22 set for sf=0 although MAC3>>12 fits");

    /* lm=1 clamps IR1 at 0 (and IR1 still flags), lm=0 keeps it negative. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, 1000); WC(&g, 26, 1000);
    WD(&g, 0, xy(-20, 0)); WD(&g, 1, 0);
    gte_execute_instruction(&g, op(0x01, 1, 1));
    CHECK(D(&g, 9) == 0 && (FLAG(&g) & (1u << 24)), "lm=1 IR1 %d FLAG %08x", D(&g, 9), FLAG(&g));
    gte_execute_instruction(&g, op(0x01, 1, 0));
    CHECK(D(&g, 9) == -20 && !(FLAG(&g) & (1u << 24)), "lm=0 IR1 %d", D(&g, 9));

    /* RTPT: three vertices, the FIFOs fully replaced, IR0 from the last one. */
    gte_init(&g); set_identity_rt(&g);
    WC(&g, 7, 0); WC(&g, 26, 200);
    WD(&g, 0, xy(10, 10)); WD(&g, 1, 1000);
    WD(&g, 2, xy(20, 20)); WD(&g, 3, 2000);
    WD(&g, 4, xy(30, 30)); WD(&g, 5, 3000);
    WD(&g, 19, 77);   /* three pushes: the old SZ3 ends in SZ0 */
    cyc = gte_execute_instruction(&g, op(0x30, 1, 0));
    CHECK(cyc == 23, "RTPT cycles %u", cyc);
    CHECK(D(&g, 16) == 77 && D(&g, 17) == 1000 && D(&g, 18) == 2000 && D(&g, 19) == 3000,
          "RTPT SZ FIFO %d %d %d %d", D(&g, 16), D(&g, 17), D(&g, 18), D(&g, 19));
    for (int k = 0; k < 3; k++) {
        uint32_t nk = ref_divide(200, (uint32_t)(1000 * (k + 1)), &ovf);
        int32_t wx = (int32_t)(((int64_t)nk * (10 * (k + 1))) >> 16);
        CHECK((int16_t)D(&g, 12 + k) == wx, "RTPT SX%d %d want %d", k, (int16_t)D(&g, 12 + k), wx);
    }
}

/* --- NCLIP, AVSZ ------------------------------------------------------------- */

static void test_nclip_avsz(void) {
    Gte g; gte_init(&g);
    WD(&g, 12, xy(0, 0)); WD(&g, 13, xy(10, 0)); WD(&g, 14, xy(0, 10));
    WC(&g, 31, 1u << 16);
    CHECK(gte_execute_instruction(&g, 0x06) == 8, "NCLIP cycles");
    CHECK(D(&g, 24) == 100, "NCLIP anticlockwise %d", D(&g, 24));
    CHECK(FLAG(&g) == 0, "NCLIP did not reset FLAG");
    WD(&g, 13, xy(0, 10)); WD(&g, 14, xy(10, 0));
    gte_execute_instruction(&g, 0x06);
    CHECK(D(&g, 24) == -100, "NCLIP clockwise %d", D(&g, 24));
    WD(&g, 12, xy(0, 0)); WD(&g, 13, xy(5, 5)); WD(&g, 14, xy(10, 10));
    gte_execute_instruction(&g, 0x06);
    CHECK(D(&g, 24) == 0, "NCLIP collinear %d", D(&g, 24));

    /* AVSZ3 = ZSF3*(SZ1+SZ2+SZ3), OTZ = MAC0/1000h. */
    WD(&g, 16, 9999); WD(&g, 17, 100); WD(&g, 18, 200); WD(&g, 19, 300);
    WC(&g, 29, 0x555);   /* ~1/3 */
    CHECK(gte_execute_instruction(&g, 0x2D) == 5, "AVSZ3 cycles");
    CHECK(D(&g, 24) == 0x555 * 600 && D(&g, 7) == (0x555 * 600) >> 12,
          "AVSZ3 MAC0 %d OTZ %d", D(&g, 24), D(&g, 7));
    WC(&g, 30, 0x400);   /* 1/4 */
    CHECK(gte_execute_instruction(&g, 0x2E) == 6, "AVSZ4 cycles");
    CHECK(D(&g, 7) == ((0x400 * (9999 + 600)) >> 12), "AVSZ4 OTZ %d", D(&g, 7));

    /* :458-461: negative ZSF -> OTZ saturates to 0 and flags 18. */
    WC(&g, 29, -0x555);
    gte_execute_instruction(&g, 0x2D);
    CHECK(D(&g, 7) == 0 && (FLAG(&g) & (1u << 18)), "AVSZ3 negative OTZ %d FLAG %08x",
          D(&g, 7), FLAG(&g));
    /* Large positive -> OTZ saturates to FFFFh. */
    WD(&g, 17, 0xFFFF); WD(&g, 18, 0xFFFF); WD(&g, 19, 0xFFFF);
    WC(&g, 29, 0x7FFF);
    gte_execute_instruction(&g, 0x2D);
    CHECK((uint32_t)D(&g, 7) == 0xFFFFu && (FLAG(&g) & (1u << 18)), "AVSZ3 OTZ max %d", D(&g, 7));
}

/* --- MVMVA, SQR, OP ----------------------------------------------------------- */

static void test_mvmva_sqr_op(void) {
    Gte g; gte_init(&g);
    set_identity_rt(&g);
    WC(&g, 5, 7); WC(&g, 6, -8); WC(&g, 7, 9);
    WD(&g, 0, xy(100, 200)); WD(&g, 1, 300);
    WC(&g, 31, 0x7FFFF000);
    CHECK(gte_execute_instruction(&g, mvmva(1, 0, 0, 0, 0)) == 8, "MVMVA cycles");
    CHECK(D(&g, 25) == 107 && D(&g, 26) == 192 && D(&g, 27) == 309,
          "MVMVA RT*V0+TR %d %d %d", D(&g, 25), D(&g, 26), D(&g, 27));
    CHECK(D(&g, 9) == 107 && D(&g, 10) == 192 && D(&g, 11) == 309, "MVMVA IR");
    CHECK(FLAG(&g) == 0, "MVMVA did not reset FLAG: %08x", FLAG(&g));

    /* v=3 selects [IR1,IR2,IR3], cv=3 no translation. */
    WD(&g, 9, 5); WD(&g, 10, 6); WD(&g, 11, 7);
    gte_execute_instruction(&g, mvmva(1, 0, 3, 3, 0));
    CHECK(D(&g, 25) == 5 && D(&g, 26) == 6 && D(&g, 27) == 7, "MVMVA IR vector, no TR");

    /* :480-484: cv=2 (FC) is bugged: MAC = (Mx12*Vx2 + Mx13*Vx3) SAR sf*12. */
    WC(&g, 0, xy(0x1000, 0x2000)); WC(&g, 1, xy(0x3000, 0x1000));
    WC(&g, 2, xy(0x2000, 0x3000)); WC(&g, 3, xy(0x1000, 0x2000)); WC(&g, 4, 0x3000);
    WC(&g, 21, 1000); WC(&g, 22, 1000); WC(&g, 23, 1000);
    WD(&g, 0, xy(1, 2)); WD(&g, 1, 3);
    gte_execute_instruction(&g, mvmva(1, 0, 0, 2, 0));
    CHECK(D(&g, 25) == 2 * 2 + 3 * 3, "MVMVA FC bug MAC1 %d, want %d", D(&g, 25), 13);
    CHECK(D(&g, 26) == 2 * 2 + 3 * 3, "MVMVA FC bug MAC2 %d, want %d", D(&g, 26), 13);
    CHECK(D(&g, 27) == 2 * 2 + 3 * 3, "MVMVA FC bug MAC3 %d, want %d", D(&g, 27), 13);

    /* :484-488: mx=3 garbage matrix -R*10h, +R*10h, IR0, RT13 x3, RT22 x3. */
    gte_init(&g);
    WC(&g, 1, xy(0x0100, 0));   /* RT13 = 100h */
    WC(&g, 2, xy(0x0200, 0));   /* RT22 = 200h */
    WD(&g, 6, 0x00000003);      /* R = 3 */
    WD(&g, 8, 0x0040);          /* IR0 */
    WD(&g, 0, xy(0x10, 0x20)); WD(&g, 1, 0x30);
    gte_execute_instruction(&g, mvmva(0, 3, 0, 3, 0));
    int32_t m1 = -3 * 0x10 * 0x10 + 3 * 0x10 * 0x20 + 0x40 * 0x30;
    int32_t m2 = 0x100 * (0x10 + 0x20 + 0x30);
    int32_t m3 = 0x200 * (0x10 + 0x20 + 0x30);
    CHECK(D(&g, 25) == m1 && D(&g, 26) == m2 && D(&g, 27) == m3,
          "MVMVA garbage matrix %d %d %d, want %d %d %d",
          D(&g, 25), D(&g, 26), D(&g, 27), m1, m2, m3);

    /* SQR: always positive, IR saturates at 7FFFh with the flag. */
    gte_init(&g);
    WD(&g, 9, -3); WD(&g, 10, 4); WD(&g, 11, 0x7FFF);
    CHECK(gte_execute_instruction(&g, op(0x28, 0, 1)) == 5, "SQR cycles");
    CHECK(D(&g, 25) == 9 && D(&g, 26) == 16 && D(&g, 27) == 0x3FFF0001, "SQR sf=0 MAC");
    CHECK(D(&g, 9) == 9 && D(&g, 11) == 0x7FFF && (FLAG(&g) & (1u << 22)),
          "SQR sf=0 IR3 %d FLAG %08x", D(&g, 11), FLAG(&g));
    WD(&g, 9, -3); WD(&g, 10, 4); WD(&g, 11, 0x7FFF);
    gte_execute_instruction(&g, op(0x28, 1, 0));
    CHECK(D(&g, 27) == (0x3FFF0001 >> 12) && D(&g, 9) == 0, "SQR sf=1 %d %d", D(&g, 27), D(&g, 9));

    /* OP: D = (RT11, RT22, RT33). */
    gte_init(&g);
    WC(&g, 0, xy(2, 0)); WC(&g, 2, xy(3, 0)); WC(&g, 4, 4);
    WD(&g, 9, 5); WD(&g, 10, 6); WD(&g, 11, 7);
    CHECK(gte_execute_instruction(&g, op(0x0C, 0, 0)) == 6, "OP cycles");
    CHECK(D(&g, 25) == 7 * 3 - 6 * 4 && D(&g, 26) == 5 * 4 - 7 * 2 && D(&g, 27) == 6 * 2 - 5 * 3,
          "OP %d %d %d", D(&g, 25), D(&g, 26), D(&g, 27));
}

/* --- interpolation and the color FIFO --------------------------------------- */

static void test_color(void) {
    Gte g; gte_init(&g);
    /* GPF sf=1: MAC = IR*IR0 >> 12, FIFO = MAC/16 with CODE from RGBC. */
    WD(&g, 6, 0x2C000000);
    WD(&g, 8, 0x1000);
    WD(&g, 9, 0x100); WD(&g, 10, 0x200); WD(&g, 11, 0x300);
    WD(&g, 20, 0xAAAAAAAA); WD(&g, 21, 0xBBBBBBBB); WD(&g, 22, 0xCCCCCCCC);
    CHECK(gte_execute_instruction(&g, op(0x3D, 1, 0)) == 5, "GPF cycles");
    CHECK(D(&g, 25) == 0x100 && D(&g, 26) == 0x200 && D(&g, 27) == 0x300, "GPF MAC");
    CHECK((uint32_t)D(&g, 22) == 0x2C302010u, "GPF RGB2 %08x", (uint32_t)D(&g, 22));
    CHECK((uint32_t)D(&g, 20) == 0xBBBBBBBBu && (uint32_t)D(&g, 21) == 0xCCCCCCCCu,
          "color FIFO not moved down");

    /* GPL adds MAC SHL sf*12 first. */
    WD(&g, 25, 0x10); WD(&g, 26, 0x20); WD(&g, 27, 0x30);
    WD(&g, 8, 0x800); WD(&g, 9, 0x100); WD(&g, 10, 0x100); WD(&g, 11, 0x100);
    CHECK(gte_execute_instruction(&g, op(0x3E, 1, 0)) == 5, "GPL cycles");
    CHECK(D(&g, 25) == 0x90 && D(&g, 26) == 0xA0 && D(&g, 27) == 0xB0,
          "GPL MAC %x %x %x", D(&g, 25), D(&g, 26), D(&g, 27));

    /* Color FIFO saturation: MAC/16 > FFh -> FFh and FLAG.21..19; < 0 -> 0. */
    WD(&g, 8, 0x1000); WD(&g, 9, 0x7FFF); WD(&g, 10, -0x100); WD(&g, 11, 0x0FF0);
    gte_execute_instruction(&g, op(0x3D, 1, 0));
    CHECK(((uint32_t)D(&g, 22) & 0xFFFFFFu) == 0xFF00FFu, "saturated RGB %06x",
          (uint32_t)D(&g, 22) & 0xFFFFFFu);
    CHECK((FLAG(&g) & (7u << 19)) == ((1u << 21) | (1u << 20)), "color FLAG %08x", FLAG(&g));
    CHECK(!(FLAG(&g) & (1u << 31)), "color saturation set FLAG.31 (it must not)");

    /* DPCS with IR0 = 0: MAC = RGB SHL 16 SAR 12 -> FIFO = RGB. With IR0 =
     * 1000h it lands on FC. */
    gte_init(&g);
    WD(&g, 6, 0x30405060);   /* CODE 30, B 40, G 50, R 60 */
    WD(&g, 8, 0);
    CHECK(gte_execute_instruction(&g, op(0x10, 1, 0)) == 8, "DPCS cycles");
    CHECK((uint32_t)D(&g, 22) == 0x30405060u, "DPCS IR0=0 RGB2 %08x", (uint32_t)D(&g, 22));
    WC(&g, 21, 0x10 << 4); WC(&g, 22, 0x20 << 4); WC(&g, 23, 0x30 << 4);
    WD(&g, 8, 0x1000);
    gte_execute_instruction(&g, op(0x10, 1, 0));
    CHECK((uint32_t)D(&g, 22) == 0x30302010u, "DPCS IR0=1000h RGB2 %08x", (uint32_t)D(&g, 22));

    /* INTPL: MAC = IR SHL 12, then towards FC by IR0. IR0 = 0 keeps IR. */
    WD(&g, 8, 0); WD(&g, 9, 0x400); WD(&g, 10, 0x500); WD(&g, 11, 0x600);
    CHECK(gte_execute_instruction(&g, op(0x11, 1, 0)) == 8, "INTPL cycles");
    CHECK(D(&g, 9) == 0x400 && D(&g, 10) == 0x500 && D(&g, 11) == 0x600, "INTPL IR0=0");
    CHECK((uint32_t)D(&g, 22) == 0x30605040u, "INTPL RGB2 %08x", (uint32_t)D(&g, 22));
}

/* --- cycle table, :314-352 ---------------------------------------------------- */

static void test_cycles(void) {
    static const struct { uint32_t cmd, cyc; const char* name; } t[] = {
        {0x01,15,"RTPS"},{0x06,8,"NCLIP"},{0x0C,6,"OP"},{0x10,8,"DPCS"},{0x11,8,"INTPL"},
        {0x12,8,"MVMVA"},{0x13,19,"NCDS"},{0x14,13,"CDP"},{0x16,44,"NCDT"},{0x1B,17,"NCCS"},
        {0x1C,11,"CC"},{0x1E,14,"NCS"},{0x20,30,"NCT"},{0x28,5,"SQR"},{0x29,8,"DCPL"},
        {0x2A,17,"DPCT"},{0x2D,5,"AVSZ3"},{0x2E,6,"AVSZ4"},{0x30,23,"RTPT"},{0x3D,5,"GPF"},
        {0x3E,5,"GPL"},{0x3F,39,"NCCT"},
    };
    Gte g;
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        gte_init(&g);
        WC(&g, 26, 1);
        uint32_t c = gte_execute_instruction(&g, t[i].cmd | (1u << 19));
        CHECK(c == t[i].cyc, "%s cycles %u, want %u", t[i].name, c, t[i].cyc);
    }
}

int main(void) {
    test_registers();
    test_rtps();
    test_nclip_avsz();
    test_mvmva_sqr_op();
    test_color();
    test_cycles();
    printf("gte_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
