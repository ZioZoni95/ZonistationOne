/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 ZioZoni95
 *
 * Part of ZoniStation One, a PlayStation 1 emulator.
 * See LICENSE for the full licence text and THIRD-PARTY.md for the
 * components of this project that have other authors.
 */
/*
 * cpu_exec_test.c - the R3000A as it executes: small programs assembled into
 * RAM and stepped through the real core (cpu_execution.c, cpu_decode.c,
 * cpu_instructions.c, cpu_exceptions.c, cpu_icache.c), against psx-spx
 * cpuspecifications.md:
 *   :171-178   load delay: the next opcode sees the OLD value; an IRQ between
 *              them completes the load during handling
 *   :201-243   LWL/LWR at every alignment and pairing, no delay between them
 *   :250-256   ADD/ADDI/SUB trap on overflow and leave rd unchanged
 *   :258-265   SLT/SLTU signed versus unsigned
 *   :325-333   divide errors: no exception, the documented garbage
 *   :341-359   jumps link $+8; the delay slot always executes; BLTZAL/BGEZAL
 *              link whether or not they branch, comparing $ra before linking
 *   :370-378   SYSCALL/BREAK are immediate (no delay slot executed)
 *   :551-583   CAUSE ExcCode and BD
 *   :585-591   SR mode stack pushed on entry; :673-679 RFE pops it
 *   :631-637   EPC, or EPC of the branch with BD set
 *   :691-695   BadVaddr on address errors only
 *   :697-703   general vector 80000080h with BEV=0
 *   :599-605   cache isolation: stores do not reach memory
 * The bus is a RAM array: everything outside RAM reads as a NOP.
 */
#include <stdio.h>
#include <string.h>
#include "log.h"

LogLevel current_log_level = LOG_LEVEL_SILENT;
void log_print(LogCategory category, LogLevel level, const char* format, ...) {
    (void)category; (void)level; (void)format;
}
LogLevel log_get_current_level(void) { return LOG_LEVEL_SILENT; }

#include "../src/cpu/cpu_execution.c"
#include "../src/cpu/cpu_decode.c"
#include "../src/cpu/cpu_registers.c"
#include "../src/cpu/cpu_exceptions.c"
#include "../src/cpu/cpu_instructions.c"
#include "../src/cpu/cpu_icache.c"
#include "../src/cpu/cpu_init.c"

/* --- the machine around the CPU --------------------------------------------- */

const uint32_t REGION_MASK[8] = {
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0x7fffffff, 0x1fffffff, 0xffffffff, 0xffffffff
};
uint32_t g_bus_ram_load_stall = 3;
bool g_bus_dma_window_open = false;

static Interconnect g_inter;
static Ram          g_ram;
static Cpu          g_cpu;

static uint8_t* ram_at(uint32_t addr) {
    uint32_t p = addr & 0x1FFFFFFFu;
    return (p < 0x800000) ? &g_ram.data[p & (RAM_SIZE - 1)] : NULL;
}
uint32_t interconnect_load32(Interconnect* i, uint32_t a) {
    (void)i; uint8_t* p = ram_at(a); uint32_t v = 0;
    if (p) memcpy(&v, p, 4);
    return v;
}
uint16_t interconnect_load16(Interconnect* i, uint32_t a) {
    (void)i; uint8_t* p = ram_at(a); uint16_t v = 0;
    if (p) memcpy(&v, p, 2);
    return v;
}
uint8_t interconnect_load8(Interconnect* i, uint32_t a) { (void)i; uint8_t* p = ram_at(a); return p ? *p : 0; }
void interconnect_store32(Interconnect* i, uint32_t a, uint32_t v) { (void)i; uint8_t* p = ram_at(a); if (p) memcpy(p, &v, 4); }
void interconnect_store16(Interconnect* i, uint32_t a, uint16_t v) { (void)i; uint8_t* p = ram_at(a); if (p) memcpy(p, &v, 2); }
void interconnect_store8(Interconnect* i, uint32_t a, uint8_t v) { (void)i; uint8_t* p = ram_at(a); if (p) *p = v; }

void eventq_dispatch_due(Interconnect* inter) { (void)inter; }
void debugger_check_breakpoint(Debugger* d, Cpu* c) { (void)d; (void)c; }
const char* disassemble_mips(uint32_t instr, uint32_t pc) { (void)instr; (void)pc; return ""; }
bool handle_a0_syscall(Cpu* c) { (void)c; return false; }
void handle_b0_syscall(Cpu* c) { (void)c; }
void handle_c0_syscall(Cpu* c) { (void)c; }
void gte_init(Gte* g) { (void)g; }
uint32_t gte_execute_instruction(Gte* g, uint32_t i) { (void)g; (void)i; return 1; }
int32_t gte_read_control_register(Gte* g, uint32_t r) { (void)g; (void)r; return 0; }
int32_t gte_read_data_register(Gte* g, uint32_t r) { (void)g; (void)r; return 0; }
void gte_write_control_register(Gte* g, uint32_t r, int32_t v) { (void)g; (void)r; (void)v; }
void gte_write_data_register(Gte* g, uint32_t r, int32_t v) { (void)g; (void)r; (void)v; }

/* --- an assembler, enough for the tests --------------------------------------- */

#define R(rs, rt, rd, sh, fn) ((uint32_t)(((rs) << 21) | ((rt) << 16) | ((rd) << 11) | ((sh) << 6) | (fn)))
#define I(op, rs, rt, imm)    ((uint32_t)(((op) << 26) | ((rs) << 21) | ((rt) << 16) | ((uint32_t)(imm) & 0xFFFF)))
#define NOP        0u
#define ADDU(d,s,t) R(s, t, d, 0, 0x21)
#define ADD(d,s,t)  R(s, t, d, 0, 0x20)
#define SUB(d,s,t)  R(s, t, d, 0, 0x22)
#define SLT(d,s,t)  R(s, t, d, 0, 0x2A)
#define SLTU(d,s,t) R(s, t, d, 0, 0x2B)
#define SRA(d,t,sh) R(0, t, d, sh, 0x03)
#define SRLV(d,t,s) R(s, t, d, 0, 0x06)
#define JR(s)       R(s, 0, 0, 0, 0x08)
#define JALR(d,s)   R(s, 0, d, 0, 0x09)
#define SYSCALL     0x0000000Cu
#define BREAK       0x0000000Du
#define MFHI(d)     R(0, 0, d, 0, 0x10)
#define MFLO(d)     R(0, 0, d, 0, 0x12)
#define MULT(s,t)   R(s, t, 0, 0, 0x18)
#define MULTU(s,t)  R(s, t, 0, 0, 0x19)
#define DIV(s,t)    R(s, t, 0, 0, 0x1A)
#define DIVU(s,t)   R(s, t, 0, 0, 0x1B)
#define BLTZAL(s,o) I(1, s, 0x10, o)
#define BGEZAL(s,o) I(1, s, 0x11, o)
#define JAL(target) ((uint32_t)((3u << 26) | (((target) >> 2) & 0x3FFFFFFu)))
#define BEQ(s,t,o)  I(4, s, t, o)
#define ADDI(t,s,i) I(8, s, t, i)
#define ADDIU(t,s,i) I(9, s, t, i)
#define LUI(t,i)    I(0xF, 0, t, i)
#define ORI(t,s,i)  I(0xD, s, t, i)
#define LH(t,o,s)   I(0x21, s, t, o)
#define LWL(t,o,s)  I(0x22, s, t, o)
#define LW(t,o,s)   I(0x23, s, t, o)
#define LWR(t,o,s)  I(0x26, s, t, o)
#define SW(t,o,s)   I(0x2B, s, t, o)
#define MTC0(t,rd)  ((uint32_t)((0x10u << 26) | (4u << 21) | ((t) << 16) | ((rd) << 11)))
#define RFE         0x42000010u

#define CODE  0xA0010000u   /* KSEG1: uncached, so no i-cache state between tests */
#define DATA  0xA0020000u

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

/* Load a program at CODE, reset the CPU onto it with BEV=0. */
static Cpu* load(const uint32_t* prog, int n) {
    memset(&g_inter, 0, sizeof(g_inter));
    memset(&g_ram, 0, sizeof(g_ram));
    g_inter.ram = &g_ram;
    cpu_init(&g_cpu, &g_inter);
    g_inter.cpu = &g_cpu;
    g_cpu.sr = 0;                       /* BEV=0: vectors in RAM (:697-703) */
    g_cpu.downcount = 1 << 30;
    for (int i = 0; i < n; i++) interconnect_store32(&g_inter, CODE + 4u * (uint32_t)i, prog[i]);
    g_cpu.pc = CODE;
    g_cpu.next_pc = CODE + 4;
    return &g_cpu;
}
static void step(Cpu* c, int n) { while (n--) cpu_run_next_instruction(c); }
static uint32_t excode(const Cpu* c) { return (c->cause >> 2) & 0x1F; }

/* --- load delay ------------------------------------------------------------------ */

static void test_load_delay(void) {
    const uint32_t p[] = { LW(2, 0, 1), ADDU(3, 2, 0), ADDU(4, 2, 0) };
    Cpu* c = load(p, 3);
    interconnect_store32(&g_inter, DATA, 0x12345678);
    c->regs[1] = DATA; c->regs[2] = 0x1111;
    step(c, 1);
    CHECK(c->regs[2] == 0x1111, "loaded value visible before the next opcode completed");
    step(c, 1);
    CHECK(c->regs[3] == 0x1111, "delay-slot opcode saw %08x, want the old value", c->regs[3]);
    CHECK(c->regs[2] == 0x12345678, "load not landed after the delay slot");
    step(c, 1);
    CHECK(c->regs[4] == 0x12345678, "second opcode after the load %08x", c->regs[4]);

    /* The delay-slot opcode writes the same register: its write wins. */
    const uint32_t p2[] = { LW(2, 0, 1), ADDIU(2, 0, 5), NOP };
    c = load(p2, 3);
    interconnect_store32(&g_inter, DATA, 0x12345678);
    c->regs[1] = DATA;
    step(c, 3);
    CHECK(c->regs[2] == 5, "delay-slot write lost to the load: %08x", c->regs[2]);

    /* Two loads back to back into one register. */
    const uint32_t p3[] = { LW(2, 0, 1), LW(2, 4, 1), ADDU(3, 2, 0), NOP };
    c = load(p3, 4);
    interconnect_store32(&g_inter, DATA, 0xAAAA0001);
    interconnect_store32(&g_inter, DATA + 4, 0xBBBB0002);
    c->regs[1] = DATA; c->regs[2] = 7;
    step(c, 4);
    CHECK(c->regs[3] == 0xAAAA0001, "lw;lw;use read %08x", c->regs[3]);
    CHECK(c->regs[2] == 0xBBBB0002, "second load %08x", c->regs[2]);

    /* :175-177: an IRQ between the load and the next opcode completes the
     * load during handling. */
    const uint32_t p4[] = { LW(2, 0, 1), ADDU(3, 2, 0) };
    c = load(p4, 2);
    interconnect_store32(&g_inter, DATA, 0x0BADF00D);
    c->regs[1] = DATA; c->regs[2] = 1;
    c->sr = 1u | (1u << 10);           /* IEc, IM bit for IRQ (cause bit 10) */
    step(c, 1);
    g_inter.irq_status = 1; g_inter.irq_mask = 1;
    step(c, 1);
    CHECK(excode(c) == 0 && c->epc == CODE + 4, "IRQ not taken at the next opcode (code %u epc %08x)",
          excode(c), c->epc);
    CHECK(c->regs[2] == 0x0BADF00D, "load did not complete during the IRQ: %08x", c->regs[2]);
    CHECK(c->regs[3] == 0, "the interrupted opcode ran");
}

/* --- LWL / LWR --------------------------------------------------------------------- */

static uint32_t ref_lwl(uint32_t rt, uint32_t w, uint32_t k) {
    return (rt & (0x00FFFFFFu >> (8 * k))) | (w << (8 * (3 - k)));
}
static uint32_t ref_lwr(uint32_t rt, uint32_t w, uint32_t k) {
    return (rt & (uint32_t)(0xFFFFFF00ull << (8 * (3 - k)))) | (w >> (8 * k));
}

static void test_lwl_lwr(void) {
    static const uint8_t mem[8] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 };
    uint32_t w0;
    memcpy(&w0, mem, 4);
    int bad = 0;

    /* Every (lwl offset, lwr offset) pair inside one word, back to back with no
     * delay between them (:207-215), starting from a known register. */
    for (uint32_t kl = 0; kl < 4; kl++) {
        for (uint32_t kr = 0; kr < 4; kr++) {
            const uint32_t p[] = { LWL(2, kl, 1), LWR(2, kr, 1), NOP, ADDU(3, 2, 0) };
            Cpu* c = load(p, 4);
            memcpy(ram_at(DATA), mem, 8);
            c->regs[1] = DATA; c->regs[2] = 0xDEADBEEF;
            step(c, 4);
            uint32_t want = ref_lwr(ref_lwl(0xDEADBEEF, w0, kl), w0, kr);
            if (c->regs[3] != want) {
                bad++;
                printf("  lwl+%u lwr+%u: %08x, want %08x\n", kl, kr, c->regs[3], want);
            }
        }
    }
    CHECK(bad == 0, "%d LWL/LWR pairings differ from the table", bad);

    /* The usual unaligned word load at each alignment (:211-214). */
    for (uint32_t a = 0; a < 4; a++) {
        const uint32_t p[] = { LWL(2, a + 3, 1), LWR(2, a, 1), NOP, ADDU(3, 2, 0) };
        Cpu* c = load(p, 4);
        memcpy(ram_at(DATA), mem, 8);
        c->regs[1] = DATA;
        step(c, 4);
        uint32_t want;
        memcpy(&want, mem + a, 4);
        CHECK(c->regs[3] == want, "unaligned word at +%u: %08x, want %08x", a, c->regs[3], want);
    }

    /* LWL/LWR also have the load delay. */
    const uint32_t p[] = { LWR(2, 0, 1), ADDU(3, 2, 0), NOP };
    Cpu* c = load(p, 3);
    memcpy(ram_at(DATA), mem, 8);
    c->regs[1] = DATA; c->regs[2] = 0x5555;
    step(c, 3);
    CHECK(c->regs[3] == 0x5555 && c->regs[2] == w0, "LWR delay: saw %08x, then %08x", c->regs[3], c->regs[2]);
}

/* --- ALU ------------------------------------------------------------------------------- */

static void test_alu(void) {
    const uint32_t p[] = { ADD(10, 9, 9), NOP };
    Cpu* c = load(p, 2);
    c->regs[9] = 0x7FFFFFFF; c->regs[10] = 0x1234;
    step(c, 1);
    CHECK(excode(c) == 0x0C, "ADD overflow ExcCode %u", excode(c));
    CHECK(c->regs[10] == 0x1234, "ADD overflow wrote rd: %08x", c->regs[10]);
    CHECK(c->epc == CODE && c->pc == 0x80000080, "ADD overflow EPC %08x PC %08x", c->epc, c->pc);

    const uint32_t p2[] = { ADDU(10, 9, 9), SUB(11, 12, 9), ADDI(13, 9, 1), NOP };
    c = load(p2, 4);
    c->regs[9] = 0x7FFFFFFF; c->regs[12] = 0x80000000;
    step(c, 1);
    CHECK(c->regs[10] == 0xFFFFFFFE && c->pc == CODE + 4, "ADDU wrapped wrong or trapped");
    step(c, 1);
    CHECK(excode(c) == 0x0C && c->epc == CODE + 4, "SUB overflow not trapped (code %u)", excode(c));
    c = load(p2 + 2, 2);
    c->regs[9] = 0x7FFFFFFF; c->regs[13] = 9;
    step(c, 1);
    CHECK(excode(c) == 0x0C && c->regs[13] == 9, "ADDI overflow");

    const uint32_t p3[] = { SLT(3, 1, 2), SLTU(4, 1, 2), SRA(5, 1, 4), SRLV(6, 1, 7), ADDIU(0, 0, 5), NOP };
    c = load(p3, 6);
    c->regs[1] = 0xFFFFFFF0; c->regs[2] = 1; c->regs[7] = 36;   /* shift amount uses 5 bits */
    step(c, 6);
    CHECK(c->regs[3] == 1 && c->regs[4] == 0, "SLT %u SLTU %u", c->regs[3], c->regs[4]);
    CHECK(c->regs[5] == 0xFFFFFFFF, "SRA %08x", c->regs[5]);
    CHECK(c->regs[6] == 0x0FFFFFFF, "SRLV by 36 (=4) %08x", c->regs[6]);
    CHECK(c->regs[0] == 0, "R0 written");
}

/* --- multiply / divide --------------------------------------------------------------- */

static void muldiv(uint32_t op, uint32_t rs, uint32_t rt, uint32_t* hi, uint32_t* lo) {
    const uint32_t p[] = { op, MFHI(3), MFLO(4), NOP };
    Cpu* c = load(p, 4);
    c->regs[1] = rs; c->regs[2] = rt;
    step(c, 4);
    *hi = c->regs[3]; *lo = c->regs[4];
}

static void test_muldiv(void) {
    uint32_t hi, lo;
    /* :325-333 */
    muldiv(DIVU(1, 2), 0x12345678, 0, &hi, &lo);
    CHECK(hi == 0x12345678 && lo == 0xFFFFFFFF, "divu /0: %08x %08x", hi, lo);
    muldiv(DIV(1, 2), 5, 0, &hi, &lo);
    CHECK(hi == 5 && lo == 0xFFFFFFFF, "div +/0: %08x %08x", hi, lo);
    muldiv(DIV(1, 2), 0xFFFFFFFB, 0, &hi, &lo);
    CHECK(hi == 0xFFFFFFFB && lo == 1, "div -/0: %08x %08x", hi, lo);
    muldiv(DIV(1, 2), 0x80000000, 0xFFFFFFFF, &hi, &lo);
    CHECK(hi == 0 && lo == 0x80000000, "div min/-1: %08x %08x", hi, lo);
    muldiv(DIV(1, 2), (uint32_t)-7, 2, &hi, &lo);
    CHECK(lo == (uint32_t)-3 && hi == (uint32_t)-1, "div -7/2: %d r %d", (int)lo, (int)hi);
    muldiv(MULT(1, 2), (uint32_t)-3, 0x40000000, &hi, &lo);
    CHECK(hi == 0xFFFFFFFF && lo == 0x40000000, "mult -3*40000000h: %08x %08x", hi, lo);
    muldiv(MULTU(1, 2), 0xFFFFFFFF, 0xFFFFFFFF, &hi, &lo);
    CHECK(hi == 0xFFFFFFFE && lo == 1, "multu max*max: %08x %08x", hi, lo);
}

/* --- branches and jumps -------------------------------------------------------------- */

static void test_branches(void) {
    /* The delay slot always executes; the target is $+4+off*4. */
    const uint32_t p[] = { BEQ(0, 0, 2), ADDIU(5, 0, 1), ADDIU(6, 0, 1), ADDIU(7, 0, 1) };
    Cpu* c = load(p, 4);
    step(c, 3);
    CHECK(c->regs[5] == 1 && c->regs[6] == 0 && c->regs[7] == 1, "BEQ: delay %u skipped %u target %u",
          c->regs[5], c->regs[6], c->regs[7]);

    /* JAL links $+8. */
    const uint32_t p2[] = { JAL(CODE + 0x40), NOP };
    c = load(p2, 2);
    step(c, 2);
    CHECK(c->regs[31] == CODE + 8, "JAL link %08x", c->regs[31]);
    CHECK(c->pc == ((CODE & 0xF0000000u) | ((CODE + 0x40) & 0x0FFFFFFFu)), "JAL target %08x", c->pc);

    /* JALR rd links $+8. */
    const uint32_t p3[] = { JALR(9, 8), NOP };
    c = load(p3, 2);
    c->regs[8] = CODE + 0x80;
    step(c, 2);
    CHECK(c->regs[9] == CODE + 8 && c->pc == CODE + 0x80, "JALR link %08x pc %08x", c->regs[9], c->pc);

    /* :356-357 BLTZAL links even when not taken. */
    const uint32_t p4[] = { BLTZAL(8, 0x10), NOP, NOP };
    c = load(p4, 3);
    c->regs[8] = 1;
    step(c, 2);
    CHECK(c->regs[31] == CODE + 8, "BLTZAL not taken did not link: %08x", c->regs[31]);
    CHECK(c->pc == CODE + 8, "BLTZAL not taken went to %08x", c->pc);

    /* ...and compares $ra's value from before the link. */
    const uint32_t p5[] = { BGEZAL(31, 0x10), NOP };
    c = load(p5, 2);
    c->regs[31] = 0x80000000;            /* negative: not taken */
    step(c, 2);
    CHECK(c->pc == CODE + 8 && c->regs[31] == CODE + 8, "BGEZAL $ra compared after linking (pc %08x)", c->pc);
}

/* --- exceptions ----------------------------------------------------------------------- */

static void test_exceptions(void) {
    /* SYSCALL is immediate: the next opcode does not run. Mode stack pushed. */
    const uint32_t p[] = { SYSCALL, ADDIU(5, 0, 1) };
    Cpu* c = load(p, 2);
    c->sr = 0x0000000Du;                 /* IEc=1 KUc=0 IEp=1 KUp=1 */
    step(c, 1);
    CHECK(excode(c) == 0x08, "SYSCALL ExcCode %u", excode(c));
    CHECK(c->epc == CODE && !(c->cause & 0x80000000u), "SYSCALL EPC %08x BD %u", c->epc, c->cause >> 31);
    CHECK(c->pc == 0x80000080, "vector %08x", c->pc);
    CHECK((c->sr & 0x3F) == ((0x0Du << 2) & 0x3C), "SR stack after entry %02x", c->sr & 0x3F);
    step(c, 1);
    CHECK(c->regs[5] == 0, "the opcode after SYSCALL ran");

    const uint32_t pb[] = { BREAK };
    c = load(pb, 1);
    step(c, 1);
    CHECK(excode(c) == 0x09, "BREAK ExcCode %u", excode(c));

    /* An exception in a branch delay slot: EPC = the branch, BD set. */
    const uint32_t p2[] = { BEQ(0, 0, 4), SYSCALL };
    c = load(p2, 2);
    step(c, 2);
    CHECK(c->epc == CODE && (c->cause & 0x80000000u), "delay-slot exception EPC %08x cause %08x",
          c->epc, c->cause);

    /* :673-679 RFE: bits 2-3 -> 0-1, 4-5 -> 2-3, 4-5 unchanged. */
    const uint32_t p3[] = { RFE };
    c = load(p3, 1);
    c->sr = 0x18u | (1u << 28);
    step(c, 1);
    CHECK((c->sr & 0x3F) == 0x16, "RFE: %02x, want 16h", c->sr & 0x3F);

    /* Misaligned loads and stores: AdEL/AdES with BadVaddr, rt untouched. */
    const uint32_t p4[] = { LW(2, 2, 1) };
    c = load(p4, 1);
    c->regs[1] = DATA; c->regs[2] = 0x77;
    step(c, 2);
    CHECK(excode(c) == 0x04 && c->badvaddr == DATA + 2, "LW misaligned: code %u badv %08x",
          excode(c), c->badvaddr);
    CHECK(c->regs[2] == 0x77, "LW misaligned wrote rt");
    const uint32_t p5[] = { SW(2, 1, 1) };
    c = load(p5, 1);
    c->regs[1] = DATA;
    step(c, 1);
    CHECK(excode(c) == 0x05 && c->badvaddr == DATA + 1, "SW misaligned: code %u badv %08x",
          excode(c), c->badvaddr);
    const uint32_t p6[] = { LH(2, 1, 1) };
    c = load(p6, 1);
    c->regs[1] = DATA;
    step(c, 1);
    CHECK(excode(c) == 0x04, "LH misaligned: code %u", excode(c));

    /* :691-695 BadVaddr is not touched by other exceptions. */
    const uint32_t p7[] = { SYSCALL };
    c = load(p7, 1);
    c->badvaddr = 0x12345678;
    step(c, 1);
    CHECK(c->badvaddr == 0x12345678, "SYSCALL changed BadVaddr");

    /* :599-605 with the cache isolated a store does not reach memory. */
    const uint32_t p8[] = { SW(2, 0, 1), NOP };
    c = load(p8, 2);
    c->regs[1] = DATA; c->regs[2] = 0xFFFFFFFF;
    c->sr = 1u << 16;
    step(c, 1);
    CHECK(interconnect_load32(&g_inter, DATA) == 0, "isolated store reached RAM");

    /* MTC0 to SR, then an IRQ is taken once IEc and IM allow it. */
    const uint32_t p9[] = { LUI(8, 0), ORI(8, 8, 0x0401), MTC0(8, 12), NOP, NOP, NOP };
    c = load(p9, 6);
    g_inter.irq_status = 1; g_inter.irq_mask = 1;
    step(c, 3);
    CHECK(c->sr == 0x401, "MTC0 SR %08x", c->sr);
    step(c, 2);
    CHECK(c->pc == 0x80000080 || c->pc == 0x80000084, "IRQ not taken after enabling (pc %08x)", c->pc);
    CHECK(excode(c) == 0 && (c->cause & (1u << 10)), "IRQ cause %08x", c->cause);
}

int main(void) {
    test_load_delay();
    test_lwl_lwr();
    test_alu();
    test_muldiv();
    test_branches();
    test_exceptions();
    printf("cpu_exec_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
