/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Instruction-pattern locators and patch emitters for usb, eth, nvservices
 * and omm (see resolve.h for API contracts and docs/internals.md for firmware
 * offsets). Every locator requires a unique match, verifies surrounding
 * control flow and register liveness, and rejects overlapping spans. */
#include "resolve.h"

#define VID_NINTENDO S2DOCK_VID_NINTENDO
#define PID_DOCK 0x2003u
#define PID_DROPPED 0x2014u
#define PID_CRADLE_LAN 0x201Bu
#define PID_SWITCH2_DOCK S2DOCK_PID_SWITCH2_DOCK
#define PID_SWITCH2_LAN 0x2065u
#define PID_GATE_BIT 6u
#define USB_FILTER_VID_PID 3u

#define CMD_LED 1u
#define CMD_DEVICE_STATE 0x16u
#define CMD_SHORT_UNSTRUCT 0x15u
#define CMD_RECOVERY 0x1Au
#define CMD_DP_DISABLE 0x1Cu
#define CMD_HUB_CONTROL 0x20u
#define CMD_S2_LED 0x29u
#define CMD_SEND_VDM 0x1111u
#define CMD_ACCEPT_VDM 0x1616u
#define CMD_DP_ENTER_MODE 0x3131u
#define CMD_DP_CFG_START_HPD 0x3636u
#define CMD_STOP_HPD_EXIT_DP 0x3B3Bu
#define ALERT_CMD_DONE_MASK 4u
#define REG_OUTGOING_VDM 0x60u
#define S2_VDM_REQ (VID_NINTENDO << 16 | 1u)
#define S2_VDM_ACK_LO 0x41u
#define S2_LED_BRIGHTNESS 0xFFu
#define S2_LED_BYTES 0x14u
#define RESULT_VDM_BUSY 0x2886u

#define DOCK_DP_SLEEP_FW_LO 0x0210u
#define DOCK_DP_SLEEP_FW_HI 0x01D6u

#define RESULT_MODULE 0x86u
#define UNPLUG_FIRST 0x203u
#define UNPLUG_COUNT 4u
#define NO_REPLY_FIRST 600u
#define NO_REPLY_COUNT 50u
#define RESULT_NO_REPLY (RESULT_MODULE | 602u << 9)

#define RESULT_NO_PIN_D (RESULT_MODULE | 16u << 9)
#define PIN_D_BIT 19u
#define PIN_D_PLUG_BIT 11u
#define PIN_C_BIT 18u
#define DP_CONFIG_PIN_D 0x806u

#define STATUS_WINDOW 20
#define LOAD_WINDOW 12
#define PROLOGUE_WINDOW 24
#define EPILOGUE_WINDOW 8
#define RANGE_WINDOW 6
#define COPY_WINDOW 512
#define DP_ENTER_WINDOW 96
#define DP_CFG_WINDOW 32
#define VDM_WINDOW 64
#define CALL_SETUP_WINDOW 12
#define DONE_WINDOW 8

#define NOP 0xD503201Fu
#define RET 0xD65F03C0u
#define MOV_W0_WZR 0x2A1F03E0u
#define MOVZ_W0_1 0x52800020u
#define MOV_X1_XZR 0xAA1F03E1u
#define MOVZ_W2_4 (0x52800002u | ALERT_CMD_DONE_MASK << 5)

enum { EQ = 0, NE = 1, HS = 2, LO = 3, HI = 8 };

struct text {
    const uint32_t *w;
    size_t n;
    const uint8_t *targets; /* bit i: a direct branch goes to word i (index_targets), or NULL */
};

/* Module byte offset of word i (.text starts at offset 0), and its inverse (`index_of` rejects zero words). */
static uint64_t pc(size_t i) { return 4 * (uint64_t)i; }
static size_t word_of(const struct text *t, uint64_t a) { return a % 4 == 0 && a / 4 < t->n ? (size_t)(a / 4) : t->n; }
static size_t index_of(const struct text *t, uint64_t a)
{
    size_t i = word_of(t, a);
    return i < t->n && t->w[i] ? i : t->n;
}

/* --- AArch64 instruction predicates and encoders -------------------------- */

static unsigned rd(uint32_t w) { return w & 31; }
static unsigned rn(uint32_t w) { return (w >> 5) & 31; }
static unsigned rm(uint32_t w) { return (w >> 16) & 31; }
static int is_saved(unsigned r) { return r >= 19 && r <= 28; } /* x19..x28: callee-saved */
static int is_temp(unsigned r) { return r >= 8 && r <= 15; }   /* x8..x15: caller-saved temporaries */

static int64_t sext(uint32_t v, unsigned bits)
{
    uint32_t sign = 1u << (bits - 1);
    return (int64_t)(v ^ sign) - (int64_t)sign;
}

/* movz / movn / movk: kind is opc (0 movn, 2 movz, 3 movk). */
static int move_wide(uint32_t w, unsigned *kind, unsigned *imm, unsigned *shift)
{
    unsigned hw = (w >> 21) & 3;
    *kind = (w >> 29) & 3;
    *imm = (w >> 5) & 0xFFFF;
    *shift = hw * 16;
    return (w & 0x1F800000) == 0x12800000 && *kind != 1 && (hw <= 1 || (w >> 31));
}

static int movz_imm(uint32_t w, unsigned *imm) { *imm = (w >> 5) & 0xFFFFu; return (w & 0x7FE00000u) == 0x52800000u; }
static int movz_w(uint32_t w, unsigned *imm) { return !(w >> 31) && movz_imm(w, imm); }
static int is_movz32(uint32_t w, unsigned imm) { return (w & ~31u) == (0x52800000u | imm << 5); }
static int is_zero_reg(uint32_t w, unsigned reg)
{
    return w == (0x2A1F03E0u | reg) || w == (0xAA1F03E0u | reg) || w == (0x52800000u | reg) || w == (0xD2800000u | reg);
}

static int track_wide(uint32_t w, uint64_t value[32], uint32_t *known)
{
    unsigned kind, imm, shift, r = rd(w);
    if (!move_wide(w, &kind, &imm, &shift))
        return 0;
    if (r < 31) {
        if (kind == 2)
            value[r] = (uint64_t)imm << shift, *known |= 1u << r;
        else if (kind == 3 && (*known >> r & 1))
            value[r] = (value[r] & ~(0xFFFFULL << shift)) | (uint64_t)imm << shift;
        else
            *known &= ~(1u << r);
        if (!(w >> 31))
            value[r] &= 0xFFFFFFFFu;
    }
    return 1;
}

static int is_add_sub_imm(uint32_t w) { return (w & 0x1F800000) == 0x11000000; }
static unsigned imm12(uint32_t w) { return ((w >> 10) & 0xFFF) << (((w >> 22) & 1) ? 12 : 0); }
static int is_add_x_imm(uint32_t w, unsigned d, unsigned n, unsigned *imm)
{
    if ((w & 0xFFC003FFu) != (0x91000000u | n << 5 | d))
        return 0;
    *imm = (w >> 10) & 0xFFFu;
    return 1;
}
static int is_cmp_imm(uint32_t w) { return (w & 0xFF800000) == 0x71000000 && rd(w) == 31; }
static int is_cmp_w(uint32_t w, unsigned r, unsigned imm) { return is_cmp_imm(w) && rn(w) == r && imm12(w) == imm; }
static int is_cmp_reg(uint32_t w) { return (w & 0xFFE0FC1Fu) == 0x6B00001Fu; }
static int is_move_reg(uint32_t w) { return (w & 0x7FE0FFE0) == 0x2A0003E0; } /* mov rd, rm (orr with wzr/xzr) */
static int saves_x(uint32_t w) { return is_move_reg(w) && w >> 31 && is_saved(rd(w)); }
static int saves_w(uint32_t w) { return is_move_reg(w) && !(w >> 31) && is_saved(rd(w)); }
static int is_and_low_bits(uint32_t w, unsigned bits) { return (w & 0xFFFFFC00) == (0x12000000 | (bits - 1) << 10); }
static int is_b(uint32_t w) { return (w & 0xFC000000) == 0x14000000; }
static int is_bl(uint32_t w) { return (w & 0xFC000000) == 0x94000000; }
static int is_call(uint32_t w) { return is_bl(w) || (w & 0xFFFFFC1F) == 0xD63F0000; } /* bl, blr */
static int is_branch_class(uint32_t w) { return ((w >> 26) & 7) == 5; }               /* branches and system ops */
static inline int is_direct_branch(uint32_t w) { return ((w & 0x5C000000u) == 0x14000000u) | ((w & 0xFF000010u) == 0x54000000u); }
static int is_frame_push(uint32_t w) { return (w & 0xFF8003FF) == 0xD10003FF || (w & 0xFFC07FFF) == 0xA9807BFD; }
static int is_pc_relative(uint32_t w) { return (w & 0x1F000000) == 0x10000000 || (w & 0x3B000000) == 0x18000000; }
static int falls_through(uint32_t w) { return !(is_b(w) || ((w & 0xFE000000) == 0xD6000000 && !is_call(w))); }
static int writes_back(uint32_t w) { return (w & 0x3B200400) == 0x38000400 || (w & 0x3A800000) == 0x28800000 || (w & 0xBE800000) == 0x0C800000; }

/* str, strb, strh, stur and stp of general registers (base writeback allowed only on sp). */
static int is_store(uint32_t w)
{
    int pair = (w & 0x7E400000) == 0x28000000;
    int single = (w & 0x3FC00000) == 0x39000000 || (w & 0x3FE00000) == 0x38000000 || (w & 0x3FE00C00) == 0x38200800;
    return (pair || single) && (!writes_back(w) || rn(w) == 31);
}

/* Conservative bitmask of registers (0..31) that `w` may modify. */
static uint32_t written_regs(uint32_t w)
{
    uint32_t m;
    if (is_call(w))
        return 0x4007FFFFu; /* x0..x18 and x30 */
    if (is_branch_class(w)) /* mrs / sysl write rd; Horizon svc may clobber x0..x18 */
        return (w & 0xFFE00000u) == 0xD5200000u ? 1u << rd(w) : (w & 0xFFE0001Fu) == 0xD4000001u ? 0x7FFFFu : 0;
    if (is_store(w))
        return 0;
    m = 1u << rd(w);
    if ((w & 0x3F000000u) == 0x08000000u) /* exclusive-store / swap status */
        m |= 1u << rm(w);
    if ((w & 0x3A000000u) == 0x28000000u || (w & 0x3F600000u) == 0x08600000u)
        m |= 1u << ((w >> 10) & 31);
    return writes_back(w) ? m | 1u << rn(w) : m;
}

static int may_write(uint32_t w, unsigned r) { return (int)((written_regs(w) >> r) & 1u); }
static int mentions(uint32_t w, unsigned r) { return rd(w) == r || rn(w) == r || rm(w) == r; }
static uint64_t branch_target(uint32_t w, uint64_t at) { return at + (uint64_t)(sext(w & 0x3FFFFFF, 26) * 4); }
static uint64_t target_at(const struct text *t, size_t k) { return branch_target(t->w[k], pc(k)); }

static int cond_branch(uint32_t w, uint64_t at, unsigned cond, uint64_t *target)
{
    *target = at + (uint64_t)(sext((w >> 5) & 0x7FFFF, 19) * 4);
    return (w & 0xFF000010) == 0x54000000 && (w & 15) == cond;
}

/* Signed word displacement of any direct branch (b/bl, b.cond, cbz/cbnz, tbz/tbnz); branchless. */
static inline int64_t branch_disp(uint32_t w)
{
    uint64_t d26 = (uint64_t)sext(w & 0x3FFFFFFu, 26);
    uint64_t d19 = (uint64_t)sext((w >> 5) & 0x7FFFFu, 19);
    uint64_t d14 = (uint64_t)sext((w >> 5) & 0x3FFFu, 14);
    uint64_t m14 = -(uint64_t)((w >> 25) & 1u);
    uint64_t m26 = -(uint64_t)((w & 0x60000000u) == 0);
    uint64_t d = d19 ^ ((d19 ^ d14) & m14);
    return (int64_t)(d ^ ((d ^ d26) & m26));
}

static inline int direct_word(uint32_t w, size_t i, size_t n, size_t *out)
{
    int64_t k;
    if (!is_direct_branch(w))
        return 0;
    k = (int64_t)i + branch_disp(w);
    if (k < 0 || (size_t)k >= n)
        return 0;
    *out = (size_t)k;
    return 1;
}

static int direct_target(uint32_t w, uint64_t at, uint64_t *target)
{
    if (!is_direct_branch(w))
        return 0;
    *target = at + (uint64_t)(branch_disp(w) * 4);
    return 1;
}

static int is_tbz(uint32_t w, unsigned nz, unsigned bit) { return (w & 0xFFF80000u) == (0x36000000u | nz << 24 | bit << 19); }
static int tbz_at(const struct text *t, size_t k, unsigned nz, unsigned bit, uint64_t *to) { return is_tbz(t->w[k], nz, bit) && direct_target(t->w[k], pc(k), to); }
static int cbnz_w0(const struct text *t, size_t k, uint64_t *to) { return (t->w[k] & 0xFF00001Fu) == 0x35000000u && direct_target(t->w[k], pc(k), to); }

/* ldrb / ldrh / ldr (0x39400000) or strb / strh / str (0x39000000) rt, [rn, #off]; returns byte width or 0. */
static unsigned mem_unsigned(uint32_t w, uint32_t op, unsigned *off)
{
    if ((w & 0x3FC00000u) != op)
        return 0;
    *off = ((w >> 10) & 0xFFFu) << (w >> 30);
    return 1u << (w >> 30);
}
static unsigned load_unsigned(uint32_t w, unsigned *off) { return mem_unsigned(w, 0x39400000u, off); }
static unsigned store_unsigned(uint32_t w, unsigned *off) { return mem_unsigned(w, 0x39000000u, off); }

static uint32_t rel(uint64_t at, uint64_t target, unsigned bits, int *ok)
{
    int64_t delta = (int64_t)(target - at), words = delta / 4;
    if (delta % 4 || words < -((int64_t)1 << (bits - 1)) || words >= ((int64_t)1 << (bits - 1)))
        *ok = 0;
    return (uint32_t)words & ((1u << bits) - 1);
}

static uint32_t enc_b(uint64_t at, uint64_t to, int *ok) { return 0x14000000u | rel(at, to, 26, ok); }
static uint32_t enc_bl(uint64_t at, uint64_t to, int *ok) { return 0x94000000u | rel(at, to, 26, ok); }
static uint32_t enc_b_cond(unsigned c, uint64_t at, uint64_t to, int *ok) { return 0x54000000u | rel(at, to, 19, ok) << 5 | c; }
static uint32_t enc_cbz(unsigned w, uint64_t at, uint64_t to, int *ok) { return 0x34000000u | rel(at, to, 19, ok) << 5 | w; }
static uint32_t enc_cbnz(unsigned w, uint64_t at, uint64_t to, int *ok) { return enc_cbz(w, at, to, ok) | 1u << 24; }
static uint32_t enc_cbz_x(unsigned x, uint64_t at, uint64_t to, int *ok) { return enc_cbz(x, at, to, ok) | 1u << 31; }
static uint32_t enc_tbz(unsigned w, unsigned b, uint64_t at, uint64_t to, int *ok) { return 0x36000000u | b << 19 | rel(at, to, 14, ok) << 5 | w; }
static uint32_t enc_tbnz(unsigned w, unsigned b, uint64_t at, uint64_t to, int *ok) { return enc_tbz(w, b, at, to, ok) | 1u << 24; }
static uint32_t enc_adr(unsigned x, uint64_t at, uint64_t to, int *ok)
{
    int64_t d = (int64_t)(to - at);
    if (d < -((int64_t)1 << 20) || d >= ((int64_t)1 << 20))
        *ok = 0;
    return 0x10000000u | ((uint32_t)d & 3u) << 29 | ((uint32_t)((uint64_t)d >> 2) & 0x7FFFFu) << 5 | x;
}
static uint32_t enc_ldrh(unsigned t, unsigned n, unsigned offset) { return 0x79400000u | (offset / 2) << 10 | n << 5 | t; }
static uint32_t enc_strh(unsigned t, unsigned n, unsigned offset) { return 0x79000000u | (offset / 2) << 10 | n << 5 | t; }
static uint32_t enc_ldr_w(unsigned t, unsigned n, unsigned offset) { return 0xB9400000u | (offset / 4) << 10 | n << 5 | t; }
static uint32_t enc_str_w(unsigned t, unsigned n, unsigned offset) { return 0xB9000000u | (offset / 4) << 10 | n << 5 | t; }
static uint32_t enc_movz(unsigned r, unsigned imm) { return 0x52800000u | imm << 5 | r; }
static uint32_t enc_movk_x(unsigned r, unsigned imm, unsigned shift) { return 0xF2800000u | (shift / 16) << 21 | imm << 5 | r; }
static uint32_t enc_mov_x(unsigned d, unsigned m) { return 0xAA0003E0u | m << 16 | d; }
static uint32_t enc_mov_w(unsigned d, unsigned m) { return 0x2A0003E0u | m << 16 | d; }
static uint32_t enc_add_x(unsigned d, unsigned n, unsigned imm) { return 0x91000000u | imm << 10 | n << 5 | d; }
static uint32_t enc_cmp(unsigned r, unsigned imm) { return 0x7100001Fu | imm << 10 | r << 5; }
static uint32_t enc_sub(unsigned r, unsigned imm) { return 0x51000000u | imm << 10 | r << 5 | r; }
static uint32_t enc_ccmp_imm(unsigned r, unsigned i, unsigned f, unsigned c) { return 0x7A400800u | i << 16 | c << 12 | r << 5 | f; }
static uint32_t enc_csel(unsigned d, unsigned n, unsigned m, unsigned c) { return 0x1A800000u | m << 16 | c << 12 | n << 5 | d; }

#define CMD_ARGS(pd, cmd) enc_mov_x(0, pd), MOV_X1_XZR, MOVZ_W2_4, enc_movz(3, cmd)

/* --- shared checks -------------------------------------------------------- */

/* True when `[first, end)` contains no PC-relative instruction (`adr`, `adrp`, literal `ldr`). */
static int movable(const uint32_t *w, size_t first, size_t end) { while (first < end && !is_pc_relative(w[first])) first++; return first == end; }

/* Direct-branch target bitmap for `.text` up to 1 MiB (2 bits/word: bit 0 >=1
 * branch, bit 1 >=2 branches), avoiding full-module scans in `branched_into_except`. */
static uint8_t target_index[(1u << 20) / 4 / 4];

static unsigned target_bits(const uint8_t *index, size_t i) { return (index[i / 4] >> (i % 4 * 2)) & 3u; }

static void mark_target(size_t k)
{
    unsigned b = 1u << (k % 4 * 2);
    uint8_t v = target_index[k / 4];
    target_index[k / 4] = (uint8_t)(v | ((v & b) << 1) | b);
}

static void index_targets(struct text *t)
{
    const uint32_t *w = t->w;
    size_t n = t->n, base = 0, k;
    uint8_t pos[65];

    if (n > 4 * sizeof target_index)
        return;
    for (k = 0; k < (n + 3) / 4; k++)
        target_index[k] = 0;
    for (; base + 64 <= n; base += 64) {
        size_t m = 0;
        for (uint32_t j = 0; j < 64; j++) {
            pos[m] = (uint8_t)j;
            m += (size_t)is_direct_branch(w[base + j]);
        }
        for (size_t p = 0; p < m; p++) {
            size_t i = base + pos[p];
            int64_t d = (int64_t)i + branch_disp(w[i]);
            if (d >= 0 && (size_t)d < n)
                mark_target((size_t)d);
        }
    }
    for (size_t i = base; i < n; i++)
        if (direct_word(w[i], i, n, &k))
            mark_target(k);
    t->targets = target_index;
}

/* Single-pass scan for direct branches into `[f1, f1+n1)` (outside `[o1, o1+on1)`)
 * or `[f2, f2+n2)` (outside `[o2, o2+on2)`). Fixed 64-word branchless chunks
 * auto-vectorise (NEON/SSE) and only enter the exact check on rare candidate hits. */
static int branched_into_pair(const struct text *t, size_t f1, size_t n1, size_t o1, size_t on1,
                              size_t f2, size_t n2, size_t o2, size_t on2)
{
    const uint32_t *w = t->w;
    size_t n = t->n, base = 0;
    uint32_t uf1 = (uint32_t)f1, un1 = (uint32_t)n1, uf2 = (uint32_t)f2, un2 = (uint32_t)n2;

    for (; n < (1u << 29) && base + 64 <= n; base += 64) {
        uint32_t hit = 0;
        for (uint32_t j = 0; j < 64; j++) {
            uint32_t x = w[base + j], s5 = x >> 5;
            uint32_t d26 = ((x & 0x3FFFFFFu) ^ (1u << 25)) - (1u << 25);
            uint32_t d19 = ((s5 & 0x7FFFFu) ^ (1u << 18)) - (1u << 18);
            uint32_t d14 = ((s5 & 0x3FFFu) ^ (1u << 13)) - (1u << 13);
            uint32_t d = (x & 0x02000000u) ? d14 : d19;
            uint32_t k = (uint32_t)base + j + ((x & 0x60000000u) ? d : d26);
            hit |= (uint32_t)((k - uf1) < un1) | (uint32_t)((k - uf2) < un2);
        }
        if (hit) {
            for (size_t i = base; i < base + 64; i++) {
                size_t k;
                if (direct_word(w[i], i, n, &k)
                    && ((k - f1 < n1 && (i < o1 || i >= o1 + on1))
                        || (k - f2 < n2 && (i < o2 || i >= o2 + on2))))
                    return 1;
            }
        }
    }
    for (size_t i = base; i < n; i++) {
        size_t k;
        if (direct_word(w[i], i, n, &k)
            && ((k - f1 < n1 && (i < o1 || i >= o1 + on1))
                || (k - f2 < n2 && (i < o2 || i >= o2 + on2))))
            return 1;
    }
    return 0;
}

/* Is a word of `[first, first + count)` the target of a direct branch outside `[own, own + own_n)`? */
static int branched_into_except(const struct text *t, size_t first, size_t count, size_t own, size_t own_n)
{
    size_t end = first + count, k = first, target;
    if (t->targets && end <= t->n && own + own_n <= t->n) {
        for (; k < end; k++) {
            unsigned tb = target_bits(t->targets, k);
            size_t mine = 0;
            if (!tb)
                continue;
            for (size_t i = own; i < own + own_n; i++)
                mine += direct_word(t->w[i], i, t->n, &target) && target == k;
            if (mine == 0 || (mine == 1 && (tb & 2u)))
                return 1;
            if (mine > 1)
                break;
        }
        if (k == end)
            return 0;
    }
    return branched_into_pair(t, first, count, own, own_n, 0, 0, 0, 0);
}

static int branched_into(const struct text *t, size_t first, size_t count) { return branched_into_except(t, first, count, 0, 0); }

/* Smallest index in `[i, lim)` with `(w[k] & mask) == val`, or `lim`. Fixed 64-word
 * chunks auto-vectorise (NEON/SSE) without early-exit barriers. */
static size_t find_masked(const uint32_t *w, size_t lim, size_t i, uint32_t mask, uint32_t val)
{
    for (; i < lim && lim - i >= 64; i += 64) {
        uint32_t hit = 0;
        for (uint32_t j = 0; j < 64; j++)
            hit |= ((w[i + j] & mask) == val) ? ~0u : 0u;
        if (hit)
            break;
    }
    for (; i < lim; i++)
        if ((w[i] & mask) == val)
            return i;
    return lim;
}

/* Smallest index in `[i, lim)` holding `bl target`, or `lim`. */
static size_t find_bl(const uint32_t *w, size_t i, size_t lim, size_t target)
{
    uint32_t t = (uint32_t)target;
    for (; i < lim && lim - i >= 64; i += 64) {
        uint32_t hit = 0, base = (uint32_t)i;
        for (uint32_t j = 0; j < 64; j++)
            hit |= (w[i + j] == (0x94000000u | ((t - (base + j)) & 0x3FFFFFFu))) ? ~0u : 0u;
        if (hit)
            break;
    }
    for (; i < lim; i++)
        if (w[i] == (0x94000000u | ((uint32_t)(target - i) & 0x3FFFFFFu)))
            return i;
    return lim;
}

static int same_words(const uint32_t *a, const uint32_t *b, size_t n) { while (n && *a == *b) a++, b++, n--; return n == 0; }
static int has(const uint32_t *w, size_t n, uint32_t word) { while (n && *w != word) w++, n--; return n != 0; }

static void drop_clobbered(int *r, size_t n, uint32_t clob)
{
    for (size_t i = 0; i < n; i++)
        if (r[i] >= 0 && (clob >> r[i] & 1u))
            r[i] = -1;
}

static int has_saved(const int *r, unsigned mask)
{
    for (unsigned i = 0; mask; i++, mask >>= 1)
        if ((mask & 1u) && r[i] < 19)
            return 0;
    return 1;
}

static void clear_changes(struct s2dock_change *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i].name = NULL;
        out[i].offset = 0;
        out[i].count = 0;
    }
}

static int save_arg(uint32_t w, uint32_t live, unsigned xm, unsigned wm, int *saved)
{
    unsigned m = rm(w);
    if (m >= 8 || !(live >> m & 1u))
        return 0;
    if (!((xm >> m & 1u) ? saves_x(w) : (wm >> m & 1u) && saves_w(w)) || saved[m] >= 0)
        return 0;
    saved[m] = (int)rd(w);
    return 1;
}

static void emit(struct s2dock_change *c, const char *name, uint64_t off, const uint32_t *seq, uint32_t n)
{
    c->name = name, c->offset = off, c->count = n;
    for (uint32_t i = 0; i < n; i++)
        c->words[i] = seq[i];
}
#define EMIT(c, name, off, ...) do { \
    const uint32_t seq_[] = {__VA_ARGS__}; \
    (void)sizeof(char[sizeof seq_ / sizeof seq_[0] <= S2DOCK_MAX_WORDS ? 1 : -1]); \
    emit(c, name, off, seq_, (uint32_t)(sizeof seq_ / sizeof seq_[0])); \
} while (0)

static int module_134_head(const struct text *t, size_t at, uint64_t *ne_to)
{
    const uint32_t *w = t->w;
    return at + 3 <= t->n && is_and_low_bits(w[at], 9) && rn(w[at]) == 0
           && is_cmp_w(w[at + 1], rd(w[at]), RESULT_MODULE) && cond_branch(w[at + 2], pc(at + 2), NE, ne_to);
}

/* Index of the `ret` reached by straight-line code from `first` within
 * EPILOGUE_WINDOW words, or `t->n` if another branch/system op comes first. */
static size_t return_after(const struct text *t, size_t first)
{
    for (size_t k = first; k < first + EPILOGUE_WINDOW && k < t->n; k++) {
        if (t->w[k] == RET)
            return k;
        if (is_branch_class(t->w[k]))
            break;
    }
    return t->n;
}

/* Can control flow from `entry` reach `at` without an unbridged return/jump? */
static int reaches_within_fn(const struct text *t, size_t entry, size_t at)
{
    uint64_t furthest = pc(entry), target;
    for (size_t k = entry; k < at; k++) {
        if (is_branch_class(t->w[k]) && !is_call(t->w[k]) && direct_target(t->w[k], pc(k), &target)
            && target > furthest && target <= pc(at))
            furthest = target;
        if ((!falls_through(t->w[k]) || t->w[k] == 0) && furthest <= pc(k))
            return 0;
    }
    return 1;
}

/* The nearest frame push at most `window` words before `at`, or t->n. */
static size_t frame_entry(const struct text *t, size_t at, size_t window)
{
    for (size_t s = at; s-- > 0 && at - s <= window;)
        if (is_frame_push(t->w[s]))
            return s;
    return t->n;
}

/* Finds another copy of the `size`-word epilogue at `epilogue`: nearest before
 * `before`, else nearest after the epilogue, or t->n if none is within COPY_WINDOW. */
static size_t find_epilogue_copy(const struct text *t, size_t epilogue, size_t size, size_t before)
{
    size_t after = epilogue + size;
    for (size_t s = before; s >= size && before - s < COPY_WINDOW; s--)
        if (same_words(t->w + s - size, t->w + epilogue, size))
            return s - size;
    for (size_t s = after; s + size <= t->n && s - after < COPY_WINDOW; s++)
        if (same_words(t->w + s, t->w + epilogue, size))
            return s;
    return t->n;
}

/* --- identity (out[0]): rewrites PID 0x2014 -> 0x2062 after 0x2003 -------- */

static const char *identity(const struct text *t, struct s2dock_change *out)
{
    const uint32_t *w = t->w;
    size_t hits = 0, at = 0, lim = t->n > 5 ? t->n - 5 : 0;
    for (size_t i = 0; (i = find_masked(w, lim, i, ~31u, 0x52800000u | PID_DOCK << 5)) < lim; i++) {
        uint64_t accept, reject;
        if (!is_movz32(w[i + 3], PID_DROPPED)
            || !is_cmp_reg(w[i + 1]) || !is_cmp_reg(w[i + 4]) || rn(w[i + 1]) != rn(w[i + 4])
            || rm(w[i + 1]) != rd(w[i]) || rm(w[i + 4]) != rd(w[i + 3])
            || rn(w[i + 1]) == rd(w[i]) || rn(w[i + 4]) == rd(w[i + 3])
            || !cond_branch(w[i + 2], pc(i + 2), EQ, &accept) || accept != pc(i + 6)
            || !cond_branch(w[i + 5], pc(i + 5), NE, &reject))
            continue;
        hits++, at = i + 3;
    }
    if (hits != 1)
        return "identity check (0x2003 / 0x2014 comparison) not found exactly once";
    if (branched_into(t, at - 2, 3))
        return "identity check: a rewritten instruction is branched to";
    EMIT(out, "accept_switch2_dock_pid", pc(at), enc_movz(rd(w[at]), PID_SWITCH2_DOCK));
    return NULL;
}

/* --- status builder (out[16..17]): classifies 0x2062 as cradle; outputs pid/state offsets --- */

static const char *status(const struct text *t, struct s2dock_change *out, unsigned *pid_offset,
                          unsigned *state_offset)
{
    const uint32_t *w = t->w;
    const unsigned span = PID_DROPPED - PID_DOCK;
    size_t hits = 0, hi = 0, hj = 0, c, k;
    unsigned pid_word_reg = 0, diff_reg = 0, base_reg = 0, offset = 0;
    uint64_t cradle = 0;
    int ok = 1, found = 0;

    size_t lim = t->n > 3 ? t->n - 3 : 0;

    for (size_t i = 0; (i = find_masked(w, lim, i, ~31u, 0x12800000u | (PID_DOCK - 1) << 5)) < lim; i++) {
        unsigned reg = rd(w[i]);
        uint64_t unknown, target;
        if ((w[i + 1] & 0xFFE0FC00) != (0x0B400000 | 16 << 10) || rd(w[i + 1]) != reg || rn(w[i + 1]) != reg
            || !is_cmp_w(w[i + 2], reg, span) || !cond_branch(w[i + 3], pc(i + 3), HI, &unknown)
            || index_of(t, unknown) == t->n)
            continue;
        for (size_t j = i + 4; j < i + 4 + STATUS_WINDOW && j + 3 < t->n; j++) {
            if ((w[j] & 0x7F000000) != 0x34000000 || rd(w[j]) != reg
                || !is_cmp_w(w[j + 1], reg, span) || !cond_branch(w[j + 2], pc(j + 2), NE, &target) || target != unknown)
                continue;
            hits++, hi = i, hj = j, diff_reg = reg, pid_word_reg = rm(w[i + 1]);
            direct_target(w[j], pc(j), &cradle);
        }
    }
    if (hits != 1)
        return "status builder (product ID classification) not found exactly once";

    c = index_of(t, cradle);
    if (c == t->n || load_unsigned(w[c], state_offset) != 4)
        return "status builder: the 0x2003 path does not start with a 32-bit load";
    base_reg = rn(w[c]);

    for (k = hi; k-- > 0 && hi - k <= LOAD_WINDOW;) {
        if (load_unsigned(w[k], &offset) == 4 && rd(w[k]) == pid_word_reg) {
            found = rn(w[k]) == base_reg;
            break;
        }
        if (may_write(w[k], pid_word_reg) || !falls_through(w[k]))
            break;
    }
    if (!found)
        return "status builder: could not find where the product ID word is loaded";
    *pid_offset = offset + 2;

    if (branched_into(t, k + 1, hi + 3 - k))
        return "status builder: a branch joins the product ID calculation";
    for (k = hi + 4; k < hj; k++)
        if (may_write(w[k], diff_reg))
            return "status builder: the product ID difference changes before the second test";
    if (branched_into(t, hj + 1, 3))
        return "status builder: a rewritten instruction is branched to";

    EMIT(&out[0], "status_switch2_dock_range", pc(hi + 3), enc_b_cond(HI, pc(hi + 3), pc(hj + 1), &ok));
    EMIT(&out[1], "status_switch2_dock_is_cradle", pc(hj + 1),
         enc_cmp(diff_reg, PID_SWITCH2_DOCK - PID_DOCK), w[hj + 2], enc_b(pc(hj + 3), cradle, &ok));
    return ok ? NULL : "status builder: a branch does not reach";
}

/* --- vendor-query gate (out[1]): skips 0x16/0x0B/0x18 for 0x2062 and locates `vdm_fn` --- */

/* Simulates [start, end): accepts stores, move-wide, add/sub imm, and reg
 * moves; requires x0 untouched and saved once into a callee-saved register. */
static int straight_line(const uint32_t *w, size_t start, size_t end, uint64_t value[32], uint32_t *known)
{
    int saved_arg = -1;
    *known = 0;
    for (size_t k = start; k < end; k++) {
        unsigned reg = rd(w[k]);
        if (is_store(w[k]))
            continue;
        if (!track_wide(w[k], value, known)) {
            if (saves_x(w[k]) && rm(w[k]) == 0 && saved_arg < 0) {
                *known &= ~(1u << reg);
                saved_arg = (int)reg;
                continue;
            }
            if (!(is_add_sub_imm(w[k]) && !((w[k] >> 29) & 1)) && !is_move_reg(w[k]))
                return -1;
            if (reg < 31)
                *known &= ~(1u << reg);
        }
        if (reg == 0 || (int)reg == saved_arg)
            return -1;
    }
    return saved_arg;
}

static int covers_no_reply(const struct text *t, size_t r, size_t epilogue, size_t size)
{
    const uint32_t *w = t->w;
    uint64_t skip, target;
    if (r + 3 + RANGE_WINDOW + 4 + size > t->n || !module_134_head(t, r, &skip))
        return 0;
    for (size_t k = r + 3; k < r + 3 + RANGE_WINDOW; k++) {
        if (!is_add_sub_imm(w[k]) || (w[k] >> 29) != 2 || imm12(w[k]) != NO_REPLY_FIRST) {
            if (is_branch_class(w[k]) || may_write(w[k], 0))
                return 0;
            continue;
        }
        return rd(w[k]) == rn(w[k]) && is_cmp_w(w[k + 1], rn(w[k]), NO_REPLY_COUNT)
               && cond_branch(w[k + 2], pc(k + 2), HS, &target) && target == skip
               && w[k + 3] == MOV_W0_WZR && same_words(w + k + 4, w + epilogue, size);
    }
    return 0;
}

static const char *queries(const struct text *t, struct s2dock_change *out, unsigned pid_offset,
                           unsigned state_offset, uint64_t *vdm_fn)
{
    const uint32_t *w = t->w;
    size_t hits = 0, q = 0, start = 0, r, k, ret, callee;
    int saved_arg = -1, ok = 1;
    unsigned temp, writes = 0, buffer = 0;
    uint64_t range_check = 0, send_target;

    size_t lim = t->n > 3 ? t->n - 3 : 0;

    for (size_t i = 1; (i = find_masked(w, lim, i, ~31u, 0x12005400u)) < lim; i++) {
        uint64_t value[32], target;
        uint32_t known;
        size_t c = i - 1, s;
        int saved;
        if (!is_bl(w[c])
            || !is_cmp_reg(w[c + 2]) || rn(w[c + 2]) != rd(w[i])
            || !cond_branch(w[c + 3], pc(c + 3), NE, &target) || w[c + 4] != MOV_W0_WZR
            || (s = frame_entry(t, c, PROLOGUE_WINDOW)) == t->n)
            continue;
        saved = straight_line(w, s, c, value, &known);
        if (saved < 0 || !(known >> 4 & 1) || value[4] != CMD_DEVICE_STATE
            || !(known >> rm(w[c + 2]) & 1) || value[rm(w[c + 2])] != RESULT_NO_REPLY)
            continue;
        hits++, q = c, start = s, saved_arg = saved, range_check = target;
    }
    if (hits != 1)
        return "vendor-query step (request 0x16) not found exactly once";

    temp = rd(w[q + 1]);
    if (!is_temp(temp))
        return "vendor-query step: result is not masked into a plain temporary";

    for (k = start; k < q; k++)
        if (may_write(w[k], 1)) {
            writes++;
            buffer = (w[k] & 0xFF800000) == 0x91000000 && (rn(w[k]) == 0 || (int)rn(w[k]) == saved_arg)
                ? imm12(w[k]) : ~0u;
        }
    if (writes != 1 || buffer != state_offset)
        return "vendor-query step: reply buffer is not the device-state word";

    if ((ret = return_after(t, q + 5)) == t->n)
        return "vendor-query step: no plain return after the rewritten block";
    if ((r = index_of(t, range_check)) == t->n || !covers_no_reply(t, r, q + 5, ret - q - 4))
        return "vendor-query step: no range test that covers the removed comparison";
    if (branched_into(t, start + 1, q + 4 - start))
        return "vendor-query step: other code branches into it";

    send_target = target_at(t, q);
    if ((callee = index_of(t, send_target)) == t->n)
        return "vendor-query step: the request call leaves the module";
    if (callee + 2 >= t->n || w[callee] != enc_mov_w(5, 4) || !is_zero_reg(w[callee + 1], 4) || !is_b(w[callee + 2]))
        return "vendor-query step: read wrapper does not forward to the VDM request function";
    *vdm_fn = target_at(t, callee + 2);
    if (index_of(t, *vdm_fn) == t->n)
        return "vendor-query step: VDM request function leaves the module";

    if (pid_offset % 2 || pid_offset / 2 > 0xFFF)
        return "vendor-query step: product ID offset cannot be encoded";
    EMIT(out, "skip_cradle_queries_for_switch2_dock", pc(q),
         enc_ldrh(temp, (unsigned)saved_arg, pid_offset),
         enc_tbnz(temp, PID_GATE_BIT, pc(q + 1), pc(q + 4), &ok),
         enc_bl(pc(q + 2), send_target, &ok), enc_b(pc(q + 3), range_check, &ok), MOVZ_W0_1);
    return ok ? NULL : "vendor-query step: a branch does not reach";
}

/* --- DisplayPort pin assignment (out[2]): accepts plug pin D (bit 11) and locates `dp_enter`/`send_cmd` --- */

static const char *pins(const struct text *t, struct s2dock_change *out, uint64_t *copy_at, uint64_t *copy_end,
                        uint64_t *dp_enter_fn, uint64_t *send_cmd_fn)
{
    const uint32_t *w = t->w;
    size_t hits = 0, m = 0, ok = 0, ret, size, copy, entry, k, enter_calls = 0, cfg_calls = 0;
    unsigned reg = 0;
    uint64_t cmd1 = 0, cmd2 = 0;
    int reaches = 1;

    for (size_t i = 1; (i = find_masked(w, t->n, i, ~0u, enc_movz(0, RESULT_NO_PIN_D))) < t->n; i++) {
        uint64_t target;
        size_t o;
        if (!tbz_at(t, i - 1, 1, PIN_D_BIT, &target))
            continue;
        o = index_of(t, target);
        if (o + 1 >= t->n || !is_movz32(w[o], DP_CONFIG_PIN_D)
            || !is_tbz(w[o + 1], 0, PIN_C_BIT) || rd(w[o + 1]) != rd(w[i - 1]))
            continue;
        hits++, m = i, ok = o, reg = rd(w[i - 1]);
    }
    if (hits != 1)
        return "DisplayPort pin assignment check not found exactly once";

    if ((ret = return_after(t, m + 1)) == t->n)
        return "DisplayPort pin assignment check: no plain return after it";
    if (ret < m + 2 || ok <= m + 2)
        return "DisplayPort pin assignment check: no room for the second test";
    if (!movable(w, m + 1, ret))
        return "DisplayPort pin assignment check: the epilogue depends on where it sits";

    size = ret - m;
    if ((copy = find_epilogue_copy(t, m + 1, size, m - 1)) == t->n)
        return "DisplayPort pin assignment check: no second copy of the epilogue";
    if (branched_into(t, m, 3))
        return "DisplayPort pin assignment check: a rewritten instruction is branched to";

    entry = frame_entry(t, m, DP_ENTER_WINDOW);
    if (entry == t->n || !reaches_within_fn(t, entry, m))
        return "DisplayPort pin assignment check: enclosing function entry not found";
    for (k = entry + 1; k + 1 < m; k++)
        if (w[k] == enc_movz(3, CMD_DP_ENTER_MODE) && is_bl(w[k + 1]))
            enter_calls++, cmd1 = target_at(t, k + 1);
    for (k = ok + 2; k < ok + 2 + DP_CFG_WINDOW && k + 1 < t->n; k++)
        if (w[k] == enc_movz(3, CMD_DP_CFG_START_HPD) && is_bl(w[k + 1]))
            cfg_calls++, cmd2 = target_at(t, k + 1);
    if (enter_calls != 1 || cfg_calls != 1 || cmd1 != cmd2 || index_of(t, cmd1) == t->n)
        return "DisplayPort pin assignment check: BM92T36 command calls (0x3131 / 0x3636) not verified";

    *dp_enter_fn = pc(entry), *send_cmd_fn = cmd1, *copy_at = pc(copy), *copy_end = pc(copy + size);
    EMIT(out, "dp_accept_plug_pin_d", pc(m),
         enc_tbnz(reg, PIN_D_PLUG_BIT, pc(m), pc(ok), &reaches), w[m], enc_b(pc(m + 2), pc(copy), &reaches));
    return reaches ? NULL : "DisplayPort pin assignment check: a branch does not reach";
}

/* --- vendor request gate and Switch 2 dock LED message (out[3..4]) --------
 *
 * For 0x2062 (PID bit 6): fast-fails non-LED VDMs with 0x4B486 at `zero_and_unlock`,
 * and translates CMD_LED writes to 20-byte `057E0001` cmd 0x29 via reg 0x60 / 0x1111. */

/* (0x203 << 9 | 0x86) = 0x40686; subtracting it maps 134-515..518 into bits 10:9 (0x600). */
#define UNPLUG_SEQ(temp, at, to, ok) \
    0x12005400u | (temp), 0x51400000u | 0x40u << 10 | (temp) << 5 | (temp), \
    enc_sub(temp, 0x686), 0x7215741Fu | (temp) << 5, enc_b_cond(EQ, (at) + 16, to, ok)

static int unplug_check_7(const struct text *t, size_t at, uint64_t *abort_to)
{
    const uint32_t *w = t->w;
    unsigned temp = at < t->n ? rd(w[at]) : 0;
    uint64_t after;
    return at + 7 <= t->n && module_134_head(t, at, &after) && is_temp(temp) && after == pc(at + 7)
           && w[at + 3] == (0x53095400u | temp) && w[at + 4] == enc_sub(temp, UNPLUG_FIRST)
           && is_cmp_w(w[at + 5], temp, UNPLUG_COUNT) && cond_branch(w[at + 6], pc(at + 6), LO, abort_to);
}

static int unplug_check_6(const struct text *t, size_t at, uint64_t *abort_to)
{
    const uint32_t *w = t->w;
    unsigned t1, t2;
    if (at + 6 > t->n || !is_and_low_bits(w[at], 9) || rn(w[at]) != 0)
        return 0;
    t1 = rd(w[at]), t2 = rd(w[at + 1]);
    if (!is_temp(t1) || !is_temp(t2) || t1 == t2)
        return 0;
    return w[at + 1] == (0x53095400u | t2) && w[at + 2] == enc_sub(t2, UNPLUG_FIRST)
           && is_cmp_w(w[at + 3], t1, RESULT_MODULE) && w[at + 4] == (0x7A400802u | UNPLUG_COUNT << 16 | t2 << 5)
           && cond_branch(w[at + 5], pc(at + 5), LO, abort_to);
}

static const char *send_cradle_led(const struct text *t, struct s2dock_change *out, unsigned pid_offset,
                                   uint64_t send_cradle_fn, uint64_t send_cmd_fn, uint64_t *write_fn)
{
    const uint32_t *w = t->w;
    size_t s = index_of(t, send_cradle_fn), ep = 0, ep_len = 0, wb = 0, k;
    int saved[7] = {-1, -1, -1, -1, -1, -1, -1}, val_sp_off = -1, reaches = 1;
    unsigned mask = 0, tail_mask = 0, err_off = 0, ab_off = 0, temp = 8, t2 = 8;
    uint64_t write_block_fn = 0, lo1 = 0, lo2 = 0, ab1 = 0, ab2 = 0, ne1 = 0, ne2 = 0, abort_fn = 0;
    uint32_t live_args = 0x3Fu;

    if (s == t->n || (w[s] & 0xFFC003FFu) != 0xD10003FFu || imm12(w[s]) < 0x40u)
        return "VDM send helper: missing stack frame at entry";

    for (k = s + 1; k < s + VDM_WINDOW && k + 40 < t->n; k++) {
        if (!ep && w[k] == enc_movz(0, RESULT_VDM_BUSY)) {
            size_t ret = return_after(t, k + 1);
            if (ret != t->n && ret > k + 1)
                ep = k + 1, ep_len = ret - ep + 1;
        }
        if (ep && k >= ep + ep_len + 8 && is_bl(w[k]) && (w[k - 1] & 0xFFFFFC1Fu) == 0xD37EF402u
            && (w[k - 2] & 0xFFE0FC00u) == 0xB8605800u && rd(w[k - 2]) == rn(w[k - 1])) {
            wb = k;
            break;
        }
    }
    if (!ep || !wb || ep_len != 6)
        return "VDM send helper: early epilogue or block-write call not found";
    if (!movable(w, ep, ep + ep_len - 1))
        return "VDM send helper: early epilogue is PC-relative";

    for (k = s + 1; k < wb - 2; k++) {
        unsigned imm, off, sp_off;
        uint32_t clob;
        if (k >= ep - 1 && k < ep + ep_len)
            continue;
        if (is_call(w[k]) || may_write(w[k], 6) || may_write(w[k], 7) || may_write(w[k], 2))
            return "VDM send helper: x2, x6 or w7 modified before block write";
        clob = written_regs(w[k]);
        if (saved[0] >= 19 && w[k] == enc_mov_x(0, (unsigned)saved[0]))
            mask |= 1u;
        else if (clob & 1u)
            mask &= ~1u;
        if (w[k] == enc_movz(3, REG_OUTGOING_VDM))
            mask |= 2u;
        else if (clob >> 3 & 1u)
            mask &= ~2u;
        drop_clobbered(saved, 7, clob);
        if (!save_arg(w[k], live_args, 0x03u, 0x30u, saved)) {
            if (movz_imm(w[k], &imm) && is_saved(rd(w[k])) && saved[6] < 0)
                saved[6] = (int)rd(w[k]);
            else if (load_unsigned(w[k], &off) == 4 && rn(w[k]) == 3 && off == 0 && (live_args >> 3 & 1u)
                     && k + 1 < wb - 2 && store_unsigned(w[k + 1], &sp_off) == 4
                     && rn(w[k + 1]) == 31 && rd(w[k + 1]) == rd(w[k]))
                val_sp_off = (int)sp_off;
        }
        live_args &= ~clob;
    }
    if (!has_saved(saved, 0x73u) || val_sp_off < 0 || mask != 3u)
        return "VDM send helper: saved registers or outgoing register 0x60 setup not verified";

    write_block_fn = target_at(t, wb);
    if (index_of(t, write_block_fn) == t->n)
        return "VDM send helper: block-write target or tail out of bounds";
    if (!unplug_check_6(t, wb + 1, &lo1) || lo1 != pc(ep))
        return "VDM send helper: post-write unplug check not verified";
    if (store_unsigned(w[wb + 7], &err_off) != 4 || rn(w[wb + 7]) != 29 || rd(w[wb + 7]) != 0 || !cbnz_w0(t, wb + 8, &ab1))
        return "VDM send helper: post-write abort check not verified";

    if (!has(w + wb + 9, 4, enc_mov_x(0, (unsigned)saved[0])) || !has(w + wb + 9, 4, enc_mov_x(1, (unsigned)saved[1]))
        || !has(w + wb + 9, 4, MOVZ_W2_4) || !has(w + wb + 9, 4, enc_movz(3, CMD_SEND_VDM))
        || !is_bl(w[wb + 13]) || target_at(t, wb + 13) != send_cmd_fn)
        return "VDM send helper: 0x1111 command call not verified";
    if (!unplug_check_7(t, wb + 14, &lo2) || lo2 != pc(ep))
        return "VDM send helper: post-0x1111 unplug check not verified";
    if (w[wb + 21] != w[wb + 7] || !cbnz_w0(t, wb + 22, &ab2))
        return "VDM send helper: post-0x1111 abort check not verified";
    if (!is_cmp_w(w[wb + 23], (unsigned)saved[4], 1) || !cond_branch(w[wb + 24], pc(wb + 24), NE, &ne1) || ne1 != pc(ep)
        || !is_cmp_w(w[wb + 25], (unsigned)saved[5], CMD_RECOVERY)
        || !cond_branch(w[wb + 26], pc(wb + 26), NE, &ne2) || ne2 != pc(ep))
        return "VDM send helper: recovery command gate not verified";

    for (k = wb + 27; k < wb + 29; k++)
        if (is_zero_reg(w[k], 0))
            tail_mask |= 1u;
        else if (is_movz32(w[k], 1) && is_temp(rd(w[k])))
            temp = rd(w[k]), tail_mask |= 2u;
    if (tail_mask != 3u || w[wb + 29] != (0x38206800u | (unsigned)saved[6] << 16 | (unsigned)saved[0] << 5 | temp)
        || !same_words(w + wb + 30, w + ep, ep_len))
        return "VDM send helper: duplicate epilogue not verified";

    if (ab1 != pc(wb + 36) || ab2 != pc(wb + 38) || w[wb + 36] != w[wb + 38]
        || !is_add_x_imm(w[wb + 36], 0, 29, &ab_off) || ab_off != err_off
        || !is_bl(w[wb + 37]) || !is_bl(w[wb + 39]))
        return "VDM send helper: abort stubs not found after return";
    abort_fn = target_at(t, wb + 37);
    if (target_at(t, wb + 39) != abort_fn || index_of(t, abort_fn) == t->n)
        return "VDM send helper: abort stub target mismatch";
    if (branched_into_except(t, wb - 1, 41, wb - 2, 42))
        return "VDM send helper: a rewritten instruction is branched to";

    while (t2 <= 15 && (t2 == temp || mentions(w[wb - 2], t2) || mentions(w[wb - 1], t2)))
        t2++;
    if (t2 > 15)
        return "VDM send helper: no free temporary before the block write";
    {
        uint64_t base = pc(wb - 2), do_write = base + 16, s2_fill = base + 120, ab_pc = base + 160;
        EMIT(out, "vdm_led_send_switch2_dock", base,
             enc_ldrh(t2, (unsigned)saved[0], pid_offset),
             enc_tbnz(t2, PID_GATE_BIT, base + 4, s2_fill, &reaches),
             w[wb - 2], w[wb - 1], enc_bl(do_write, write_block_fn, &reaches),
             UNPLUG_SEQ(temp, base + 20, pc(ep), &reaches),
             w[wb + 7], enc_cbnz(0, base + 44, ab_pc, &reaches),
             w[wb + 9], w[wb + 10], w[wb + 11], w[wb + 12],
             enc_bl(base + 64, send_cmd_fn, &reaches),
             UNPLUG_SEQ(temp, base + 68, pc(ep), &reaches),
             w[wb + 21], enc_cbnz(0, base + 92, ab_pc, &reaches),
             w[wb + 23], enc_ccmp_imm((unsigned)saved[5], CMD_RECOVERY, 0, EQ),
             enc_b_cond(NE, base + 104, pc(ep), &reaches),
             enc_movz(temp, 1), w[wb + 29], enc_b(base + 116, pc(ep), &reaches),
             enc_ldr_w(temp, 6, 0), enc_str_w(temp, 2, 0),
             enc_ldr_w(t2, 31, (unsigned)val_sp_off), enc_cmp(t2, 0),
             enc_csel(temp, 7, 31, NE), enc_csel(t2, 31, 7, NE),
             0x290180C0u | t2 << 10 | temp,                                        /* stp wT, wT2, [x6, #0xc] */
             enc_mov_x(1, 6), enc_movz(2, S2_LED_BYTES), enc_b(base + 156, do_write, &reaches),
             w[wb + 36], enc_bl(base + 164, abort_fn, &reaches));
    }
    if (reaches)
        *write_fn = write_block_fn;
    return reaches ? NULL : "VDM send helper: a branch does not reach";
}

static const char *vdm_query_and_led(const struct text *t, struct s2dock_change out[2], unsigned pid_offset,
                                     uint64_t vdm_fn, uint64_t send_cmd_fn, uint64_t *write_fn)
{
    const uint32_t *w = t->w;
    size_t v = index_of(t, vdm_fn), hits = 0, call = 0, u, k;
    unsigned state_reg = 31, temp, mask = 0, call_mask = 0, off = 0;
    unsigned fp_base = 0, hdr_off = ~0u, st_off = ~0u, strh_off = ~0u, str_off = ~0u, saved_hi = 0;
    int saved[7] = {-1, -1, -1, -1, -1, -1, -1}, saw_call = 0, saw_fp = 0, zero_r1 = 0, ok = 1;
    uint64_t value[32], unlock = 0, abort_1616 = 0, send_cradle_fn = 0, eq_t = 0, tb_t = 0, ret_at;
    uint32_t known = 0, live_args = 0x3Fu;
    const char *problem;

    if (v == t->n || (w[v] & 0xFFC003FFu) != 0xD10003FFu || imm12(w[v]) < 0x60u)
        return "VDM request function: missing stack frame at entry";

    for (k = v + 5; k < v + VDM_WINDOW && k + 31 < t->n; k++)
        if (w[k - 1] == enc_movz(3, CMD_ACCEPT_VDM) && is_bl(w[k])
            && target_at(t, k) == send_cmd_fn && reaches_within_fn(t, v, k))
            hits++, call = k;
    if (hits != 1)
        return "VDM request function: 0x1616 command call not found exactly once";

    for (k = call - 4; k < call; k++) {
        if (is_pc_relative(w[k]) || is_branch_class(w[k]) || is_store(w[k]))
            return "VDM request function: 0x1616 setup is not plain register moves";
        if (is_move_reg(w[k]) && (w[k] >> 31) && rd(w[k]) == 0 && is_saved(rm(w[k])))
            state_reg = rm(w[k]), mask |= 1u;
        else if (is_zero_reg(w[k], 1))
            mask |= 2u;
        else if (w[k] == MOVZ_W2_4)
            mask |= 4u;
    }
    if (mask != 7u)
        return "VDM request function: unexpected 0x1616 argument setup";

    temp = rd(w[call + 1]);
    if (!unplug_check_7(t, call + 1, &unlock))
        return "VDM request function: post-0x1616 error range check not found";

    for (k = v + 1; k < call - 4; k++) {
        unsigned r = rd(w[k]);
        uint32_t clob;
        if ((w[k] & 0xFFE003E0u) == 0xA90003E0u || (w[k] & 0xFFC003E0u) == 0xF90003E0u) {
            unsigned pair = !(w[k] & 0x40000000u);
            unsigned slot = pair ? (w[k] >> 15) & 0x7Fu : (w[k] >> 10) & 0xFFFu;
            if (slot < 4u)
                return "VDM request function: saved registers overlap [sp, #0..0x1f] VDM scratch";
            if (slot < 32u - pair)
                saved_hi |= (pair ? 3u : 1u) << slot;
            continue;
        }
        if (!saw_call && is_add_x_imm(w[k], 29, 31, &fp_base)) {
            saw_fp = 1;
            continue;
        }
        if (is_call(w[k]))
            saw_call = 1;
        clob = written_regs(w[k]);
        drop_clobbered(saved, 7, clob);
        if (save_arg(w[k], live_args, 0x0Fu, 0x30u, saved))
            known &= ~clob;
        else if (is_saved(r) && track_wide(w[k], value, &known)) {
            if ((known >> r & 1u) && value[r] == RESULT_NO_REPLY)
                saved[6] = (int)r;
        } else
            known &= ~clob;
        live_args &= ~clob;
    }
    if (!saw_fp || !saw_call || saved[0] != (int)state_reg || !has_saved(saved, 0x7Fu))
        return "VDM request function: saved arguments or 0x4B486 default result not verified";

    if (store_unsigned(w[call + 8], &off) != 4 || rn(w[call + 8]) != 31 || rd(w[call + 8]) != 0 || off >= 0x20u
        || !cbnz_w0(t, call + 9, &abort_1616) || index_of(t, abort_1616) == t->n)
        return "VDM request function: post-0x1616 abort check not verified";
    if (!is_bl(w[call + 18]))
        return "VDM request function: cradle VDM send call not found";
    send_cradle_fn = target_at(t, call + 18);

    for (k = call + 10; k < call + 18; k++) {
        unsigned w_sz;
        if (is_add_x_imm(w[k], 1, 29, &st_off))
            call_mask |= 1u;
        else if (is_add_x_imm(w[k], 2, 29, &hdr_off))
            call_mask |= 2u;
        else if ((w_sz = store_unsigned(w[k], &off)) && rn(w[k]) == 29 && rd(w[k]) == 31) {
            if (w_sz == 2)
                strh_off = off, call_mask |= 4u;
            else if (w_sz == 4)
                str_off = off, call_mask |= 8u;
        }
    }
    if (call_mask != 0xFu || !has(w + call + 10, 8, enc_mov_x(0, state_reg))
        || !has(w + call + 10, 8, enc_mov_x(3, (unsigned)saved[3]))
        || !has(w + call + 10, 8, enc_mov_w(4, (unsigned)saved[4]))
        || !has(w + call + 10, 8, enc_mov_w(5, (unsigned)saved[5]))
        || hdr_off % 8u != 0 || st_off != hdr_off + 4u || strh_off != st_off || str_off != hdr_off
        || fp_base + hdr_off < 0x20u
        || ((fp_base + hdr_off) / 8u < 32u && (saved_hi >> ((fp_base + hdr_off) / 8u) & 1u)))
        return "VDM request function: cradle VDM send argument setup not verified";

    u = index_of(t, unlock);
    if (u == t->n || u < 5 || u + 4 >= t->n)
        return "VDM request function: unlock block out of bounds";
    if (!is_and_low_bits(w[call + 19], 9) || rn(w[call + 19]) != 0
        || !cond_branch(w[call + 28], pc(call + 28), EQ, &eq_t) || eq_t != pc(u - 5)
        || !tbz_at(t, call + 29, 1, 0, &tb_t) || tb_t != pc(u - 5)
        || (w[call + 30] & 0xFFFFFFE0u) != (0x794003A0u | (st_off / 2u) << 10))
        return "VDM request function: post-send result check not verified";

    if ((w[u - 5] & 0xFF00001Fu) != (0xB4000000u | (unsigned)saved[1])
        || !direct_target(w[u - 5], pc(u - 5), &ret_at) || ret_at != unlock || !is_bl(w[u - 1]))
        return "VDM request function: reply-buffer zeroing block not verified";
    for (k = u - 4; k < u - 1; k++)
        zero_r1 |= is_zero_reg(w[k], 1);
    if (!zero_r1 || !has(w + u - 4, 3, enc_mov_x(0, (unsigned)saved[1]))
        || !has(w + u - 4, 3, enc_mov_x(2, (unsigned)saved[2])) || !is_bl(w[u + 1]))
        return "VDM request function: memset or mutex unlock call not verified";
    k = index_of(t, is_b(w[u + 2]) ? target_at(t, u + 2) : pc(u + 2));
    if (k == t->n || w[k] != enc_mov_w(0, (unsigned)saved[6]) || return_after(t, k + 1) == t->n)
        return "VDM request function: return of default 0x4B486 result not verified";
    if (branched_into_except(t, call - 3, 33, call - 4, 34))
        return "VDM request function: a rewritten instruction is branched to";

    if ((problem = send_cradle_led(t, &out[1], pid_offset, send_cradle_fn, send_cmd_fn, write_fn)) != NULL)
        return problem;

    {
        uint64_t base = pc(call - 4), zero_at = pc(u - 5);
        EMIT(&out[0], "vdm_query_switch2_dock", base,
             enc_ldrh(temp, state_reg, pid_offset),
             enc_tbz(temp, PID_GATE_BIT, base + 4, base + 24, &ok),
             enc_cmp((unsigned)saved[5], CMD_LED),
             enc_ccmp_imm((unsigned)saved[4], 1, 0, EQ),
             enc_b_cond(NE, base + 16, zero_at, &ok),
             enc_cbz_x((unsigned)saved[3], base + 20, zero_at, &ok),
             w[call - 4], w[call - 3], w[call - 2], w[call - 1],
             enc_bl(base + 40, send_cmd_fn, &ok),
             UNPLUG_SEQ(temp, base + 44, unlock, &ok),
             w[call + 8], enc_cbnz(0, base + 68, abort_1616, &ok),
             0xD2800020u | temp, enc_movk_x(temp, VID_NINTENDO, 16), enc_movk_x(temp, CMD_S2_LED, 32),
             0xF90003E0u | temp, enc_movz(7, S2_LED_BRIGHTNESS), enc_str_w(7, 31, 8),
             enc_add_x(6, 31, 0), enc_add_x(1, 29, st_off), enc_add_x(2, 29, hdr_off),
             0xF90003BFu | (hdr_off / 8u) << 10,                                  /* str xzr, [x29, #hdr_off] */
             enc_mov_x(0, state_reg), enc_mov_x(3, (unsigned)saved[3]),
             enc_mov_w(4, (unsigned)saved[4]), enc_mov_w(5, (unsigned)saved[5]),
             enc_bl(base + 128, send_cradle_fn, &ok), enc_cbnz(0, base + 132, zero_at, &ok));
    }
    return ok ? NULL : "VDM request function: a branch does not reach";
}

/* --- VDM receive thread (out[5]): accepts `057E0041` replies when `VDO1[31:16] == 0` --- */

static const char *vdm_recv_ack(const struct text *t, struct s2dock_change *out)
{
    const uint32_t *w = t->w;
    size_t hits = 0, at = 0;
    unsigned t2 = 0, s_reg = 0;
    uint64_t copy_sig = 0, wait_loop = 0;
    int reaches = 1;

    size_t lim = t->n > 18 ? t->n - 18 : 0;

    for (size_t i = 5; (i = find_masked(w, lim, i, ~31u, 0x394007E0u)) < lim; i++) {
        unsigned r1, r2, tbl_reg;
        uint64_t cs = 0, unstruct = 0, wl = 0;
        r1 = rd(w[i]), r2 = rd(w[i + 4]), tbl_reg = rn(w[i + 11]);
        if (!is_temp(r1) || !is_bl(w[i - 1]) || index_of(t, target_at(t, i - 1)) == t->n
            || !has(w + i - 5, 4, enc_add_x(1, 31, 0)) || !has(w + i - 5, 4, enc_movz(2, 0x10))
            || !saves_x(w[i + 1]) || !saves_x(w[i + 2])
            || !tbz_at(t, i + 3, 1, 7, &cs) || rd(w[i + 3]) != r1 || cs != pc(i + 16) || !w[i + 16]
            || (w[i + 4] & 0xFFFFFFE0u) != 0xB94007E0u || !is_temp(r2)
            || (w[i + 5] != (0xD350FC00u | r2 << 5 | r2) && w[i + 5] != (0x53107C00u | r2 << 5 | r2))
            || !is_cmp_w(w[i + 6], r2, CMD_SHORT_UNSTRUCT)
            || !cond_branch(w[i + 7], pc(i + 7), NE, &unstruct) || unstruct != pc(i + 11)
            || is_pc_relative(w[i + 8]) || is_branch_class(w[i + 8]) || !is_saved(rd(w[i + 8]))
            || is_pc_relative(w[i + 9]) || is_branch_class(w[i + 9]) || !is_saved(rd(w[i + 9]))
            || !is_b(w[i + 10]) || target_at(t, i + 10) != cs
            || (w[i + 11] & 0xFFFFFC00u) != (0xB8607800u | r2 << 16) || rd(w[i + 11]) != r2 || !is_saved(tbl_reg)
            || !saves_x(w[i + 12]) || !saves_x(w[i + 13])
            || !is_cmp_w(w[i + 14], r2, 1) || !cond_branch(w[i + 15], pc(i + 15), NE, &wl) || index_of(t, wl) >= i
            || !is_bl(w[i + 17]))
            continue;
        hits++, at = i, t2 = r2, copy_sig = cs, wait_loop = wl;
    }
    if (hits != 1)
        return "VDM receive thread dispatch not found exactly once";
    if (branched_into_except(t, at + 1, 15, at, 16))
        return "VDM receive thread dispatch: a rewritten instruction is branched to";

    for (s_reg = 8; s_reg <= 15; s_reg++) {
        static const unsigned char kept[] = {1, 2, 8, 9, 11, 12, 13};
        size_t j = 0;
        while (j < sizeof(kept) && s_reg != t2 && !mentions(w[at + kept[j]], s_reg))
            j++;
        if (j == sizeof(kept))
            break;
    }
    if (s_reg > 15)
        return "VDM receive thread dispatch: no free temporary";
    EMIT(out, "vdm_recv_switch2_dock_ack", pc(at),
         enc_ldrh(s_reg, 31, 0), w[at + 1], w[at + 2], enc_tbnz(s_reg, 15u, pc(at + 3), copy_sig, &reaches),
         enc_ldrh(t2, 31, 6), enc_cmp(t2, CMD_SHORT_UNSTRUCT), enc_b_cond(NE, pc(at + 6), pc(at + 10), &reaches),
         w[at + 8], w[at + 9], enc_b(pc(at + 9), copy_sig, &reaches),
         w[at + 11], w[at + 12], w[at + 13],
         enc_cmp(s_reg, S2_VDM_ACK_LO), enc_ccmp_imm(t2, 1, 4, NE), enc_b_cond(NE, pc(at + 15), wait_loop, &reaches));
    return reaches ? NULL : "VDM receive thread dispatch: a branch does not reach";
}

/* --- shared helpers for dock sleep (0x53cb0) and wake (0x53f80) ----------- */

static int dock_fw_gate(const struct text *t, size_t g, unsigned *state_reg, uint64_t *skip_to)
{
    const uint32_t *w = t->w;
    unsigned fw_off, val_reg, thr_reg;
    if (g + 5 > t->n || !is_movz32(w[g + 1], DOCK_DP_SLEEP_FW_LO))
        return 0;
    thr_reg = rd(w[g + 1]);
    if (w[g + 2] != (0x72A00000u | DOCK_DP_SLEEP_FW_HI << 5 | thr_reg)
        || load_unsigned(w[g], &fw_off) != 4 || !is_saved(*state_reg = rn(w[g])))
        return 0;
    val_reg = rd(w[g]);
    return thr_reg != val_reg && thr_reg != *state_reg
           && is_cmp_reg(w[g + 3]) && rn(w[g + 3]) == val_reg && rm(w[g + 3]) == thr_reg
           && cond_branch(w[g + 4], pc(g + 4), LO, skip_to) && index_of(t, *skip_to) != t->n;
}

static int vdm_call_setup(const struct text *t, size_t start, size_t call, uint64_t vdm_fn,
                          unsigned state_reg, unsigned expect_w4, unsigned expect_w5)
{
    const uint32_t *w = t->w;
    unsigned mask = 0;
    int w4 = -1, w5 = -1;
    if (call <= start || call - start > CALL_SETUP_WINDOW || call >= t->n || !is_bl(w[call])
        || target_at(t, call) != vdm_fn)
        return 0;
    for (size_t k = start; k < call; k++) {
        unsigned imm;
        if (is_branch_class(w[k]) || is_pc_relative(w[k]) || may_write(w[k], state_reg))
            return 0;
        if (is_store(w[k]))
            continue;
        if (w[k] == enc_mov_x(0, state_reg))
            mask |= 1u;
        else if (rd(w[k]) == 0)
            mask &= ~1u;
        if (is_zero_reg(w[k], 4))
            w4 = 0;
        else if (movz_imm(w[k], &imm) && rd(w[k]) == 4)
            w4 = (int)imm;
        else if (may_write(w[k], 4))
            w4 = -1;
        if (movz_imm(w[k], &imm) && rd(w[k]) == 5)
            w5 = (int)imm;
        else if (may_write(w[k], 5))
            w5 = -1;
    }
    return (mask & 1u) && w4 == (int)expect_w4 && w5 == (int)expect_w5;
}

static int even_no_reply_check(const struct text *t, size_t r, unsigned *temp_out, uint64_t *ok_target,
                               uint64_t *abort_target)
{
    const uint32_t *w = t->w;
    unsigned temp = r < t->n ? rd(w[r]) : 0, off;
    uint64_t store_at;
    if (r + 10 > t->n || !module_134_head(t, r, &store_at) || !is_temp(temp) || store_at != pc(r + 8)
        || w[r + 3] != (0x53097C00u | temp) || w[r + 4] != (0x121F2C00u | temp << 5 | temp)
        || w[r + 5] != enc_sub(temp, NO_REPLY_FIRST) || !is_cmp_w(w[r + 6], temp, NO_REPLY_COUNT)
        || !cond_branch(w[r + 7], pc(r + 7), LO, ok_target)
        || store_unsigned(w[r + 8], &off) != 4 || rd(w[r + 8]) != 0 || (rn(w[r + 8]) != 29 && rn(w[r + 8]) != 31)
        || !cbnz_w0(t, r + 9, abort_target) || index_of(t, *abort_target) == t->n)
        return 0;
    *temp_out = temp;
    return 1;
}

/* --- sleep (out[6..7]): sends BM92T36 0x3B3B (STOP_HPD_EXIT_DP) for 0x2062 before SC7 --- */

static const char *sleep_dp(const struct text *t, struct s2dock_change *out, unsigned pid_offset,
                            uint64_t vdm_fn, uint64_t send_cmd_fn)
{
    const uint32_t *w = t->w;
    size_t hits = 0, g = 0, c1 = 0, c2 = 0, r2, a1, a2;
    unsigned state_reg = 0, temp2 = 0;
    uint64_t skip_to = 0, ok1 = 0, abort1 = 0, ok2 = 0, abort2 = 0;
    int reaches = 1;

    size_t lim = t->n > 24 ? t->n - 24 : 0;

    for (size_t p = 1; (p = find_masked(w, lim, p, ~31u, 0x52800000u | DOCK_DP_SLEEP_FW_LO << 5)) < lim; p++) {
        size_t i = p - 1;
        unsigned sreg;
        uint64_t skip;
        if (!dock_fw_gate(t, i, &sreg, &skip))
            continue;
        for (size_t j = i + 6; j <= i + 5 + CALL_SETUP_WINDOW && j + 16 < t->n; j++) {
            unsigned t2;
            uint64_t o1, ab1, o2, ab2;
            if (!vdm_call_setup(t, i + 5, j, vdm_fn, sreg, 0, CMD_HUB_CONTROL)
                || !even_no_reply_check(t, j + 1, &t2, &o1, &ab1))
                continue;
            for (size_t k = j + 12; k <= j + 11 + CALL_SETUP_WINDOW && k + 10 < t->n; k++) {
                if (!vdm_call_setup(t, j + 11, k, vdm_fn, sreg, 1, CMD_DP_DISABLE)
                    || !even_no_reply_check(t, k + 1, &t2, &o2, &ab2))
                    continue;
                hits++, g = i, c1 = j, c2 = k, state_reg = sreg, skip_to = skip;
                ok1 = o1, abort1 = ab1, temp2 = t2, ok2 = o2, abort2 = ab2;
            }
        }
    }
    if (hits != 1)
        return "dock sleep handler (requests 0x20 and 0x1c) not found exactly once";

    r2 = c2 + 1;
    if (ok1 != ok2 || ok2 != pc(r2 + 10) || w[c1 + 9] != w[c2 + 9])
        return "dock sleep handler: range checks do not share the same targets and error slot";
    a1 = index_of(t, abort1), a2 = index_of(t, abort2);
    if (a1 + 1 >= t->n || a2 + 1 >= t->n || w[a1] != w[a2] || !is_bl(w[a1 + 1]) || !is_bl(w[a2 + 1])
        || target_at(t, a1 + 1) != target_at(t, a2 + 1) || index_of(t, target_at(t, a1 + 1)) == t->n)
        return "dock sleep handler: abort stubs for 0x20 and 0x1c are not equivalent";
    if (branched_into(t, g + 1, 4) || branched_into_except(t, r2, 10, r2, 10))
        return "dock sleep handler: a rewritten instruction is branched to";

    EMIT(&out[0], "sleep_switch2_dock_branch", pc(g + 4), enc_b_cond(LO, pc(g + 4), pc(r2 + 2), &reaches));
    EMIT(&out[1], "sleep_exit_dp_switch2_dock", pc(r2),
         enc_cbz(0, pc(r2), ok2, &reaches), enc_b(pc(r2 + 1), pc(c1 + 1), &reaches),
         enc_ldrh(temp2, state_reg, pid_offset), enc_tbz(temp2, PID_GATE_BIT, pc(r2 + 3), skip_to, &reaches),
         CMD_ARGS(state_reg, CMD_STOP_HPD_EXIT_DP), enc_bl(pc(r2 + 8), send_cmd_fn, &reaches), NOP);
    return reaches ? NULL : "dock sleep handler: a branch does not reach";
}

/* --- wake (out[8..10]): calls `dp_enter(xS)` (0x3131 + 0x3636) for 0x2062 on full wake --- */

static size_t wake_flag_guard(const struct text *t, size_t at, unsigned state_reg, uint64_t done)
{
    const uint32_t *w = t->w;
    unsigned off, imm;
    uint64_t target;
    if (at + 2 < t->n && load_unsigned(w[at], &off) == 1 && rn(w[at]) == state_reg
        && tbz_at(t, at + 1, 1, 0, &target) && rd(w[at + 1]) == rd(w[at]) && target == done)
        return at + 2;
    if (at + 3 < t->n && movz_w(w[at], &imm) && (w[at + 1] & 0xFFE0FC00u) == 0x38606800u
        && rn(w[at + 1]) == state_reg && rm(w[at + 1]) == rd(w[at])
        && tbz_at(t, at + 2, 1, 0, &target) && rd(w[at + 2]) == rd(w[at + 1]) && target == done)
        return at + 3;
    return 0;
}

static const char *wake_dp(const struct text *t, struct s2dock_change *out, unsigned pid_offset,
                           uint64_t vdm_fn, uint64_t dp_enter_fn, uint64_t *copy_at, uint64_t *copy_end)
{
    const uint32_t *w = t->w;
    size_t hits = 0, g = 0, c = 0, r, d, e = 0, ret, size, copy;
    unsigned state_reg = 0, temp = 0;
    uint64_t done = 0, abort_target = 0;
    int reaches = 1;

    size_t lim = t->n > 17 ? t->n - 17 : 0;

    for (size_t p = 1; (p = find_masked(w, lim, p, ~31u, 0x52800000u | DOCK_DP_SLEEP_FW_LO << 5)) < lim; p++) {
        size_t i = p - 1;
        unsigned sreg;
        size_t guard_end;
        uint64_t skip;
        if (!dock_fw_gate(t, i, &sreg, &skip)
            || !(guard_end = wake_flag_guard(t, i + 5, sreg, skip)))
            continue;
        for (size_t j = guard_end + 1; j <= guard_end + CALL_SETUP_WINDOW && j + 11 < t->n; j++) {
            unsigned tmp;
            uint64_t ok_at, ab_at;
            if (!vdm_call_setup(t, guard_end, j, vdm_fn, sreg, 0, CMD_DP_DISABLE)
                || !even_no_reply_check(t, j + 1, &tmp, &ok_at, &ab_at) || ok_at != skip || skip != pc(j + 11))
                continue;
            hits++, g = i, c = j, state_reg = sreg, temp = tmp, done = skip, abort_target = ab_at;
        }
    }
    if (hits != 1)
        return "dock wake handler (request 0x1c) not found exactly once";

    r = c + 1, d = c + 11;
    for (size_t k = d; k < d + DONE_WINDOW && k + 1 < t->n; k++) {
        if (is_bl(w[k])) {
            e = k + 1;
            break;
        }
        if (is_branch_class(w[k]))
            break;
    }
    if (!e)
        return "dock wake handler: completion event signal call not found";
    if ((ret = return_after(t, e)) == t->n || (size = ret - e + 1) < 5)
        return "dock wake handler: epilogue has fewer than 5 instructions";
    if (!movable(w, e, ret))
        return "dock wake handler: the epilogue depends on where it sits";
    if ((copy = find_epilogue_copy(t, e, size, d)) == t->n)
        return "dock wake handler: no second copy of the epilogue";
    if (branched_into(t, g + 1, 4) || branched_into_except(t, r, 10, r, 10) || branched_into(t, e, size))
        return "dock wake handler: a rewritten instruction is branched to";

    *copy_at = pc(copy), *copy_end = pc(copy + size);
    EMIT(&out[0], "wake_switch2_dock_branch", pc(g + 4), enc_b_cond(LO, pc(g + 4), pc(e + 1), &reaches));
    /* (600 << 9 | 0x86) = 0x4B086; ror #9 shifts a non-zero module diff into bits 31:23 (>= 50). */
    EMIT(&out[1], "wake_reenter_dp_call", pc(r),
         enc_cbz(0, pc(r), done, &reaches), w[r + 8],
         0x12005400u | temp, 0x51400000u | 0x4Bu << 10 | temp << 5 | temp,
         enc_sub(temp, RESULT_MODULE), 0x13802400u | temp << 16 | temp << 5 | temp,
         enc_cmp(temp, NO_REPLY_COUNT), enc_b_cond(LO, pc(r + 7), done, &reaches),
         enc_b(pc(r + 8), abort_target, &reaches), enc_bl(pc(r + 9), dp_enter_fn, &reaches));
    EMIT(&out[2], "wake_switch2_dock_hpd", pc(e),
         enc_b(pc(e), pc(copy), &reaches), enc_ldrh(temp, state_reg, pid_offset),
         enc_tbz(temp, PID_GATE_BIT, pc(e + 2), done, &reaches),
         enc_mov_x(0, state_reg), enc_b(pc(e + 4), pc(r + 9), &reaches));
    return reaches ? NULL : "dock wake handler: a branch does not reach";
}

/* --- full wake after plug alert (out[11]): still signals `wake_dp` for 0x2062 --- */

static const char *wake_after_plug(const struct text *t, struct s2dock_change *out, unsigned pid_offset,
                                   uint64_t *copy_at, uint64_t *copy_end)
{
    const uint32_t *w = t->w;
    size_t hits = 0, at = 0, copy = 0, size = 0;
    uint64_t main_at = 0;
    int reaches = 1;

    size_t lim = t->n > 4 ? t->n - 4 : 0;

    for (size_t p = 6; (p = find_masked(w, lim, p, 0xFFE0FC1Fu, 0x3820681Fu)) < lim; p++) {
        size_t i = p - 6;
        uint64_t m;
        size_t e, ret, sz, mc, c;
        unsigned flag, state, kind, imm, shift;
        if ((w[i] & 0xFFE0FC00u) != 0x38606800u || (w[i + 1] & 0xFFFFFC1Fu) != 0x7100041Fu)
            continue;
        e = i + 7, flag = rm(w[i]), state = rn(w[i + 6]);
        if (rn(w[i + 1]) != rd(w[i])
            || !cond_branch(w[i + 2], pc(i + 2), NE, &m) || !is_saved(state)
            || !move_wide(w[i + 3], &kind, &imm, &shift) || kind != 2 || (w[i + 4] & 0xFFE0FC1Fu) != 0x8B000000u
            || rn(w[i + 4]) != state || rm(w[i + 4]) != rd(w[i + 3]) || !is_bl(w[i + 5])
            || w[i + 6] != (0x38206800u | flag << 16 | state << 5 | 31u) || (rn(w[i]) != state && rn(w[i]) != 0)
            || (ret = return_after(t, e)) == t->n || (sz = ret - e + 1) < 4
            || (mc = index_of(t, m)) <= ret || mc == t->n)
            continue;
        for (c = mc; c < mc + 40 && c + sz <= t->n && !same_words(w + c, w + e, sz); c++)
            ;
        if (c == mc + 40 || c + sz > t->n)
            continue;
        hits++, at = e, copy = c, size = sz, main_at = m;
    }
    if (hits != 1)
        return "full wake: plug-alert branch not found exactly once";
    if (!movable(w, at, at + size))
        return "full wake: the epilogue depends on where it sits";
    if (branched_into(t, at, 3))
        return "full wake: the epilogue is branched to";

    *copy_at = pc(copy), *copy_end = pc(copy + size);
    EMIT(out, "wake_after_plug_switch2_dock", pc(at),
         enc_ldrh(8, rn(w[at - 1]), pid_offset),
         enc_tbnz(8, PID_GATE_BIT, pc(at + 1), main_at, &reaches),
         enc_b(pc(at + 2), pc(copy), &reaches));
    return reaches ? NULL : "full wake: a branch does not reach";
}

static uint64_t end_of(const struct s2dock_change *c) { return c->offset + 4 * (uint64_t)c->count; }
static int span_overlaps(const struct s2dock_change *c, uint64_t b, uint64_t b_end)
{
    return c->count && b < b_end && c->offset < b_end && b < end_of(c);
}

/* --- re-docking while already USB host (out[12..13]): returns 0 instead of 134-554 for 0x2062 --- */

#define CMD_DR_SWAP 0x1818u
#define DR_HOST 0x200u
#define DR_ALREADY 0x600u
#define AGAIN_WORDS 5u
#define STARTUP_WINDOW 128u

static size_t startup_padding(const struct text *t, size_t *length)
{
    const uint32_t *w = t->w;
    for (size_t i = 1; i < STARTUP_WINDOW && i < t->n; i++) {
        size_t k = 0;
        if (w[i - 1] != 0x14000000u || w[i])
            continue;
        while (i + k < t->n && !w[i + k])
            k++;
        *length = k;
        return i;
    }
    *length = 0;
    return 0;
}

static const char *dock_again_as_host(const struct text *t, struct s2dock_change out[2], unsigned pid_offset,
                                      uint64_t send_cmd_fn)
{
    const uint32_t *w = t->w;
    size_t hits = 0, k = 0, entry, at = 0, length, z = startup_padding(t, &length);
    unsigned state = 0;
    int reaches = 1;

    size_t lim = t->n > 1 ? t->n - 1 : 0;

    for (k = 1; (k = find_masked(w, lim, k, ~0u, enc_movz(3, CMD_DR_SWAP))) < lim; k++) {
        if (!is_bl(w[k + 1]) || target_at(t, k + 1) != send_cmd_fn
            || (entry = frame_entry(t, k, 2 * PROLOGUE_WINDOW)) == t->n)
            continue;
        for (size_t i = entry; i + 9 < k; i++) {
            uint64_t swap;
            unsigned a = rd(w[i]);
            if ((w[i] & 0xFFC00000u) != 0x79400000u || !is_saved(rn(w[i]))
                || (w[i + 1] & 0xFF800000u) != 0x12000000u || rd(w[i + 1]) != a || rn(w[i + 1]) != a
                || !is_cmp_w(w[i + 2], a, DR_HOST) || !cond_branch(w[i + 3], pc(i + 3), NE, &swap) || swap <= pc(i + 8)
                || w[i + 4] != (0x11000000u | DR_ALREADY << 10) || return_after(t, i + 5) != i + 8)
                continue;
            hits++, at = i + 4, state = rn(w[i]);
        }
    }
    if (hits != 1)
        return "start in the dock: the already-host return of the data role swap not found exactly once";
    if (!z || length < AGAIN_WORDS || branched_into(t, z, AGAIN_WORDS))
        return "start in the dock: no room in the padding after the startup code";
    if (branched_into(t, at, 1))
        return "start in the dock: the already-host return is branched to";

    EMIT(&out[0], "dock_again_as_host_switch2_dock", pc(at), enc_b(pc(at), pc(z), &reaches));
    EMIT(&out[1], "dock_again_as_host_check", pc(z),
         enc_ldrh(8, state, pid_offset), w[at], 0x7200001Fu | (32u - PID_GATE_BIT) << 16 | 8u << 5,
         enc_csel(0, 31, 0, NE), enc_b(pc(z + 4), pc(at + 1), &reaches));
    return reaches ? NULL : "start in the dock: a branch does not reach";
}

/* --- dock USB switches (out[14..15]): sends `057E0001` 0x41=1 and 0x44=1 from the 1.3 s hub timer --- */

#define SWITCH_WORDS 31u
#define S2_USB_SWITCH_A 0x41u
#define S2_USB_SWITCH_B 0x44u
#define HUB_FW_MIN 0xC9Au
#define RETRY_WINDOW 64u
#define STATUS_SLOT 16

/* Does `[first, ret)` reload x30 from sp without overwriting x30 afterwards? */
static int restores_lr(const uint32_t *w, size_t first, size_t ret)
{
    int restored = 0;
    for (size_t k = first; k < ret; k++) {
        uint32_t insn = w[k];
        int pair_sp = (insn & 0xFE4003E0u) == 0xA84003E0u && ((rd(insn) == 30) != (((insn >> 10) & 31) == 30));
        int ldr_sp = (insn & 0xFFC003FFu) == 0xF94003FEu
                     || ((insn & 0xFFE003FFu) == 0xF84003FEu && ((insn >> 10) & 3) != 2);
        if (pair_sp || ldr_sp)
            restored = 1;
        else if (may_write(insn, 30))
            restored = 0;
    }
    return restored;
}

static size_t end_padding(const struct text *t, size_t count)
{
    size_t z = t->n;
    while (z > 0 && t->w[z - 1] == 0)
        z--;
    return t->n - z < count || z == 0 || branched_into(t, z, t->n - z) ? 0 : t->n - count;
}

static const char *usb_switches(const struct text *t, struct s2dock_change out[2], unsigned pid_offset,
                                uint64_t send_cmd_fn, uint64_t write_fn)
{
    const uint32_t *w = t->w;
    size_t hits = 0, hook = 0, c;
    unsigned pd = 0;
    uint64_t out_at = 0, target;
    int reaches = 1;

    size_t lim = t->n > 4 ? t->n - 4 : 0;

    for (size_t p = 2; (p = find_masked(w, lim, p, ~0u, 0x6B08013Fu)) < lim; p++) {
        size_t i = p - 2;
        unsigned b, o;
        if (w[i + 4] != 0x11000529u)
            continue;
        b = rn(w[i]), o = (w[i] >> 10) & 0xFFFu;
        if ((w[i] & 0xFFC0001Fu) != 0xB9400009u || (w[i + 1] & 0xFFC0001Fu) != 0xB9400008u || rn(w[i + 1]) != b
            || (w[i + 3] & 0xFF00001Fu) != 0x5400000Au
            || w[i + 5] != 0x6B08013Fu || w[i + 6] != (0xB9000009u | o << 10 | b << 5))
            continue;
        for (size_t k = i; k-- > 0 && i - k < RETRY_WINDOW;) {
            size_t back, ret, e;
            if ((w[k] & 0xFFC0001Fu) != 0xB9400008u || rn(w[k]) != b || !is_cmp_w(w[k + 1], 8, HUB_FW_MIN)
                || !cond_branch(w[k + 2], pc(k + 2), LO, &target) || (back = index_of(t, target)) == t->n
                || (ret = return_after(t, back)) == t->n || !restores_lr(w, back, ret))
                continue;
            e = frame_entry(t, k, RETRY_WINDOW + PROLOGUE_WINDOW);
            if (e == t->n || e != frame_entry(t, i, RETRY_WINDOW + PROLOGUE_WINDOW) || !reaches_within_fn(t, e, i))
                continue;
            hits++, hook = k + 2, pd = b, out_at = target;
            break;
        }
    }
    if (hits != 1 || !is_saved(pd))
        return "USB switches: the hub timer's old-firmware return not found exactly once";
    if ((c = end_padding(t, SWITCH_WORDS)) == 0)
        return "USB switches: no room at the end of the code";
    if (branched_into(t, hook, 1))
        return "USB switches: the hub timer's return is branched to";

    EMIT(&out[0], "usb_switches_switch2_dock", pc(c),
         enc_ldrh(8, pd, pid_offset), enc_tbz(8, PID_GATE_BIT, pc(c + 1), pc(c + 6), &reaches),
         enc_adr(1, pc(c + 2), pc(c + 25), &reaches), enc_bl(pc(c + 3), pc(c + 7), &reaches),
         enc_adr(1, pc(c + 4), pc(c + 28), &reaches), enc_bl(pc(c + 5), pc(c + 7), &reaches),
         enc_b(pc(c + 6), out_at, &reaches),
         0xA9BE7BFDu, 0xF9000BE1u,                                    /* stp x29, x30, [sp, #-0x20]! ; str x1, [sp, #0x10] */
         CMD_ARGS(pd, CMD_ACCEPT_VDM), enc_bl(pc(c + 13), send_cmd_fn, &reaches),
         enc_mov_x(0, pd), 0xF9400BE1u, enc_movz(2, 12), enc_movz(3, REG_OUTGOING_VDM),
         enc_bl(pc(c + 18), write_fn, &reaches),
         CMD_ARGS(pd, CMD_SEND_VDM), 0xA8C27BFDu, enc_b(pc(c + 24), send_cmd_fn, &reaches),
         S2_VDM_REQ, S2_USB_SWITCH_A, 1, S2_VDM_REQ, S2_USB_SWITCH_B, 1);
    EMIT(&out[1], "usb_switches_timer_branch", pc(hook), enc_b_cond(LO, pc(hook), pc(c), &reaches));
    return reaches ? NULL : "USB switches: a branch does not reach";
}

static char left_out[384];

static void leave_out(struct s2dock_change *out, size_t first, size_t count, const char *why)
{
    size_t n = 0;
    clear_changes(out + first, count);
    if (!why || !*why)
        return;
    while (left_out[n])
        n++;
    if (n && n + 6 >= sizeof left_out)
        return;
    if (n)
        left_out[n++] = ';', left_out[n++] = ' ';
    while (*why && n + 1 < sizeof left_out)
        left_out[n++] = *why++;
    if (*why && n >= 3)
        left_out[n - 3] = left_out[n - 2] = left_out[n - 1] = '.';
    left_out[n] = 0;
}

int s2dock_resolve(const uint32_t *words, size_t count, struct s2dock_change out[S2DOCK_CHANGES],
                   const char **error)
{
    struct text t = {words, count, NULL};
    unsigned pid_offset = 0, state_offset = 0;
    uint64_t vdm_fn = 0, dp_enter_fn = 0, send_cmd_fn = 0, write_fn = 0;
    uint64_t pin_copy_at = 0, pin_copy_end = 0, wake_copy_at = 0, wake_copy_end = 0;
    uint64_t plug_copy_at = 0, plug_copy_end = 0;
    const char *problem, *why;

    clear_changes(out, S2DOCK_CHANGES);
    left_out[0] = 0;
    index_targets(&t);

    if ((problem = identity(&t, &out[0])) == NULL
        && (problem = status(&t, &out[STATUS_SLOT], &pid_offset, &state_offset)) == NULL
        && (problem = queries(&t, &out[1], pid_offset, state_offset, &vdm_fn)) == NULL
        && (problem = pins(&t, &out[2], &pin_copy_at, &pin_copy_end, &dp_enter_fn, &send_cmd_fn)) == NULL) {
        if ((why = vdm_query_and_led(&t, &out[3], pid_offset, vdm_fn, send_cmd_fn, &write_fn)) != NULL
            || (why = vdm_recv_ack(&t, &out[5])) != NULL)
            leave_out(out, 3, 3, why);
        if ((why = sleep_dp(&t, &out[6], pid_offset, vdm_fn, send_cmd_fn)) != NULL
            || (why = wake_dp(&t, &out[8], pid_offset, vdm_fn, dp_enter_fn, &wake_copy_at, &wake_copy_end)) != NULL) {
            leave_out(out, 6, 6, why);
            wake_copy_at = wake_copy_end = 0;
        } else if ((why = wake_after_plug(&t, &out[11], pid_offset, &plug_copy_at, &plug_copy_end)) != NULL) {
            leave_out(out, 11, 1, why);
            plug_copy_at = plug_copy_end = 0;
        }
        if ((why = dock_again_as_host(&t, &out[12], pid_offset, send_cmd_fn)) != NULL)
            leave_out(out, 12, 2, why);
        if (!write_fn || (why = usb_switches(&t, &out[14], pid_offset, send_cmd_fn, write_fn)) != NULL)
            leave_out(out, 14, 2, write_fn ? why : "USB switches: register block-write helper not found");
    }

    for (int i = 0; !problem && i < S2DOCK_CHANGES; i++) {
        if (span_overlaps(&out[i], pin_copy_at, pin_copy_end))
            problem = "a change rewrites the epilogue the pin patch returns through";
        else if (span_overlaps(&out[i], wake_copy_at, wake_copy_end)
                 || span_overlaps(&out[i], plug_copy_at, plug_copy_end))
            problem = "a change rewrites the epilogue the wake patch returns through";
        for (int j = i + 1; !problem && j < S2DOCK_CHANGES; j++)
            if (span_overlaps(&out[i], out[j].offset, end_of(&out[j])))
                problem = "two changes overlap";
    }
    if (error)
        *error = problem ? problem : left_out[0] ? left_out : NULL;
    return problem ? -1 : 0;
}

/* --- eth: retries 057E:201B interface queries once in place with 057E:2065 --- */

static int eth_filter_fn(const uint32_t *w, uint64_t *x0_out)
{
    uint64_t v0 = 0;
    unsigned mask = 0, kind, imm, shift;
    for (size_t k = 0; w[4] == RET && k < 4; k++) {
        if (is_zero_reg(w[k], 1))
            mask |= 8u;
        else if (move_wide(w[k], &kind, &imm, &shift) && (w[k] >> 31) && rd(w[k]) == 0 && shift <= 32
                 && kind == (shift ? 3u : 2u))
            v0 = (v0 & ~(0xFFFFULL << shift)) | (uint64_t)imm << shift, mask |= 1u << shift / 16;
        else
            return 0;
    }
    *x0_out = v0;
    return mask == 0xFu;
}

static const char *eth_cradle_filter(const struct text *t)
{
    size_t dock_hits = 0;
    for (size_t p = 4; (p = find_masked(t->w, t->n, p, ~0u, RET)) < t->n; p++) {
        size_t i = p - 4;
        uint64_t v0;
        unsigned vid, pid;
        if (!eth_filter_fn(t->w + i, &v0) || (v0 & 0xFFFFu) != USB_FILTER_VID_PID)
            continue;
        vid = (unsigned)((v0 >> 16) & 0xFFFFu), pid = (unsigned)((v0 >> 32) & 0xFFFFu);
        if (vid == VID_NINTENDO && pid == PID_SWITCH2_LAN)
            return "Switch 2 dock LAN (057E:2065) is already listed";
        if (vid != VID_NINTENDO && pid == PID_CRADLE_LAN)
            return "another vendor filter uses product ID 0x201B";
        if (vid == VID_NINTENDO && pid == PID_CRADLE_LAN)
            dock_hits++;
    }
    return dock_hits == 1 ? NULL : "cradle LAN filter (057E:201B) not found exactly once";
}

static int eth_has_stack_filter_caller(const struct text *t, size_t entry)
{
    const uint32_t *w = t->w;
    size_t lo = entry > (1u << 25) ? entry - (1u << 25) + 1 : 2;
    size_t hi = t->n - entry > (1u << 25) ? entry + (1u << 25) : t->n;
    for (size_t i = lo; (i = find_bl(w, i, hi, entry)) < hi; i++) {
        unsigned x4_off = ~0u;
        int saw_x4 = 0;
        for (size_t k = i; k-- > 0 && i - k <= CALL_SETUP_WINDOW;) {
            if (is_branch_class(w[k]))
                break;
            if (!saw_x4) {
                if ((w[k] & 0xFF8003FFu) == 0x910003E4u)
                    x4_off = imm12(w[k]), saw_x4 = 1;
                else if (may_write(w[k], 4))
                    break;
            } else if ((w[k] & 0xFFC07FFFu) == 0xA90007E0u && ((w[k] >> 15) & 0x7Fu) * 8u == x4_off) {
                return 1;
            }
        }
    }
    return 0;
}

static const char *eth_query_interfaces(const struct text *t, struct s2dock_change out[S2DOCK_ETH_CHANGES])
{
    const uint32_t *w = t->w;
    size_t hits = 0, q = 0, entry = 0, a = 0, nn;
    unsigned r_count = 0, r_buf = 0, r_size = 0, r_filter = 0, r_ref = 0;
    int ldurb_off = 0, reaches = 1;
    uint64_t nonnull_fn = 0, abort_at = 0, abort_fn = 0;

    size_t lim = t->n > 30 ? t->n - 30 : 0;

    for (size_t i = 8; (i = find_masked(w, lim, i, 0xFFFFFC00u, 0x885FFC00u)) < lim; i++) {
        unsigned ref_reg = rn(w[i]), val_reg = rd(w[i]), st_reg = rm(w[i + 2]);
        uint64_t loop, ab0 = 0, nn0 = 0, target;
        int saved[6] = {-1, -1, -1, -1, -1, -1}, ref_off = -1, temp_off_val = -1;
        unsigned ptr_mask = 0, setup_mask = 0, init_temp = 31, init_off = 0, sess_off, vt_off;
        uint32_t live_args = 0x1Fu;
        size_t s, qq = i + 4;

        if (!is_saved(ref_reg)
            || w[i + 1] != (0x11000400u | val_reg << 5 | val_reg)
            || (w[i + 2] & 0xFFE0FC00u) != 0x8800FC00u || rn(w[i + 2]) != ref_reg || rd(w[i + 2]) != val_reg
            || st_reg == ref_reg || st_reg == val_reg
            || (w[i + 3] & 0xFF00001Fu) != (0x35000000u | st_reg) || !direct_target(w[i + 3], pc(i + 3), &loop)
            || loop != pc(i) || (s = frame_entry(t, i, PROLOGUE_WINDOW)) == t->n || !reaches_within_fn(t, s, i))
            continue;

        for (size_t k = s + 1; k < i; k++) {
            unsigned imm, r = rd(w[k]);
            uint32_t clob = written_regs(w[k]);
            if (is_store(w[k]))
                continue;
            if (is_branch_class(w[k])) {
                ref_off = -1;
                break;
            }
            drop_clobbered(saved, 6, clob);
            if (clob >> ref_reg & 1u)
                ref_off = -1;
            if (!save_arg(w[k], live_args, 0x1Fu, 0, saved)) {
                if (movz_imm(w[k], &imm) && r < 16)
                    saved[5] = (int)r, temp_off_val = (int)imm;
                else if ((w[k] & 0xFFE0FC00u) == 0x8B000000u && r == ref_reg
                         && ((rn(w[k]) == 0 && (live_args & 1u)) || (int)rn(w[k]) == saved[0])
                         && (int)rm(w[k]) == saved[5])
                    ref_off = temp_off_val;
            }
            live_args &= ~clob;
        }
        if (ref_off < 0 || !has_saved(saved, 0x1Fu))
            continue;

        for (size_t p = 0; p < 3; p++) {
            size_t m = qq + 3 * p;
            uint64_t fn_t, ab_t;
            unsigned arg_r = rm(w[m]);
            if (!is_move_reg(w[m]) || !(w[m] >> 31) || rd(w[m]) != 0 || !is_bl(w[m + 1])
                || !tbz_at(t, m + 2, 0, 0, &ab_t) || rd(w[m + 2]) != 0)
                break;
            fn_t = target_at(t, m + 1);
            if (p == 0)
                nn0 = fn_t, ab0 = ab_t;
            else if (fn_t != nn0 || ab_t != ab0 + 4 * p)
                break;
            ptr_mask |= (unsigned)(((int)arg_r == saved[1]) | (((int)arg_r == saved[2]) << 1) | (((int)arg_r == saved[4]) << 2));
        }
        if (ptr_mask != 7u)
            continue;

        for (size_t k = qq + 9; k < qq + 12; k++) {
            unsigned imm;
            if (w[k] == (0xA90003E0u | (unsigned)saved[3] << 10 | (unsigned)saved[2]))
                setup_mask |= 1u;
            else if (movz_w(w[k], &imm) && is_temp(rd(w[k])) && !(setup_mask & 4u))
                init_temp = rd(w[k]), init_off = imm, setup_mask |= 2u;
            else if ((setup_mask & 2u) && w[k] == (0x38606800u | init_temp << 16 | (unsigned)saved[0] << 5 | init_temp))
                setup_mask |= 4u;
        }
        if (setup_mask != 7u || (int)init_off - ref_off < -256 || (int)init_off - ref_off > 255
            || !is_cmp_w(w[qq + 12], init_temp, 1)
            || !cond_branch(w[qq + 13], pc(qq + 13), NE, &target) || target != pc(qq + 22)
            || load_unsigned(w[qq + 14], &sess_off) != 8 || rd(w[qq + 14]) != 0 || (int)rn(w[qq + 14]) != saved[0]
            || !has(w + qq + 15, 3, enc_add_x(2, 31, 0)) || !has(w + qq + 15, 3, enc_mov_x(1, (unsigned)saved[1]))
            || !has(w + qq + 15, 3, enc_mov_x(3, (unsigned)saved[4]))
            || load_unsigned(w[qq + 18], &vt_off) != 8 || rn(w[qq + 18]) != 0 || vt_off != 0 || !is_temp(rd(w[qq + 18]))
            || load_unsigned(w[qq + 19], &vt_off) != 8 || rn(w[qq + 19]) != rd(w[qq + 18])
            || rd(w[qq + 19]) != rd(w[qq + 18]) || vt_off != 0x30u
            || w[qq + 20] != (0xD63F0000u | rd(w[qq + 18]) << 5)
            || !is_b(w[qq + 21]) || target_at(t, qq + 21) != pc(qq + 23)
            || (w[qq + 22] & 0xFFE0001Fu) != 0x52800000u || (w[qq + 23] & 0xFFFFFFE0u) != (0x885FFC00u | ref_reg << 5))
            continue;

        hits++, q = qq, entry = s;
        r_count = (unsigned)saved[1], r_buf = (unsigned)saved[2], r_size = (unsigned)saved[3];
        r_filter = (unsigned)saved[4], r_ref = ref_reg, ldurb_off = (int)init_off - ref_off;
        nonnull_fn = nn0, abort_at = ab0;
    }
    if (hits != 1)
        return "usb:hs interface query wrapper not found exactly once";

    nn = index_of(t, nonnull_fn);
    if (nn + 2 >= t->n || w[nn] != 0xF100001Fu || w[nn + 1] != 0x1A9F07E0u || w[nn + 2] != RET)
        return "usb:hs interface query wrapper: pointer-check helper not verified";
    a = index_of(t, abort_at);
    if (a < q + 27 || a + 2 >= t->n || w[a - 1] != RET || !is_bl(w[a]) || !is_bl(w[a + 1]) || !is_bl(w[a + 2]))
        return "usb:hs interface query wrapper: cold abort stubs not found after return";
    abort_fn = target_at(t, a);
    if (target_at(t, a + 1) != abort_fn || target_at(t, a + 2) != abort_fn || index_of(t, abort_fn) == t->n)
        return "usb:hs interface query wrapper: abort target mismatch";
    if (!eth_has_stack_filter_caller(t, entry))
        return "usb:hs interface query wrapper: no stack-filter scan caller found";
    if (branched_into_pair(t, q + 1, 20, q + 1, 20, a, 3, q, 21))
        return "usb:hs interface query wrapper: a rewritten instruction is branched to";

    EMIT(&out[0], "eth_query_check_dock_lan", pc(q),
         enc_cbz_x(r_count, pc(q), abort_fn, &reaches),
         enc_cbz_x(r_buf, pc(q + 1), abort_fn, &reaches),
         enc_cbz_x(r_filter, pc(q + 2), abort_fn, &reaches),
         0xA90003E0u | r_size << 10 | r_buf,                           /* stp r_buf, r_size, [sp] */
         0x38400008u | ((unsigned)ldurb_off & 0x1FFu) << 12 | r_ref << 5, /* ldurb w8, [r_ref, #off] */
         enc_cmp(8, 1),
         enc_b_cond(NE, pc(q + 6), pc(q + 22), &reaches),
         w[q + 14], w[q + 15], w[q + 16], w[q + 17], w[q + 18], w[q + 19], w[q + 20],
         enc_ldr_w(8, r_count, 0), enc_ldrh(9, r_filter, 4),
         0x2A000108u,                                                  /* orr w8, w8, w0 */
         enc_movz(10, PID_CRADLE_LAN), enc_cmp(8, 0),
         0x7A4A0120u,                                                  /* ccmp w9, w10, #0, eq */
         enc_b_cond(EQ, pc(q + 20), pc(a), &reaches));
    EMIT(&out[1], "eth_query_retry_switch2_dock", pc(a),
         enc_movz(9, PID_SWITCH2_LAN), enc_strh(9, r_filter, 4), enc_b(pc(a + 2), pc(q + 7), &reaches));
    return reaches ? NULL : "usb:hs interface query wrapper: a branch does not reach";
}

int s2dock_resolve_eth(const uint32_t *words, size_t count, struct s2dock_change out[S2DOCK_ETH_CHANGES],
                       const char **error)
{
    struct text t = {words, count, NULL};
    const char *problem;

    clear_changes(out, S2DOCK_ETH_CHANGES);
    if ((problem = eth_cradle_filter(&t)) == NULL)
        problem = eth_query_interfaces(&t, out);
    if (error)
        *error = problem;
    return problem ? -1 : 0;
}

/* --- omm: neutralises AC-OK sleep-on-boot (+F) and HDMI-CEC skip (+g) stores --- */

#define OMM_SETUP_WINDOW 256u
#define OMM_TEST_WINDOW 32u

struct omm_site {
    uint64_t object;
    unsigned flag, base, sure;
    size_t store, add;
};

static const char *omm_setup(const struct text *t, struct omm_site *o)
{
    const uint32_t *w = t->w;
    size_t getters = 0, stores = 0, callers = 0, entry;
    unsigned flag, lo12;

    size_t lim = t->n > 3 ? t->n - 3 : 0;

    for (size_t p = 1; (p = find_masked(w, lim, p, ~0u, 0x38686808u)) < lim; p++) {
        size_t i = p - 1;
        if (w[i + 2] == MOV_W0_WZR && w[i + 3] == 0x39000028u && w[i + 4] == RET
            && movz_w(w[i], &flag) && rd(w[i]) == 8)
            getters++, o->flag = flag;
    }
    if (getters != 1 || o->flag < 0x1000)
        return "the sleep byte's request handler not found exactly once";

    {
        uint32_t want_store = 0x39000008u | (o->flag & 0xFFFu) << 10;
        for (size_t i = OMM_TEST_WINDOW; (i = find_masked(w, t->n, i, 0xFFFFFC1Fu, want_store)) < t->n; i++) {
            unsigned a, add;
            size_t j, test = 0;
            if (w[i - 1] != 0x12000008u && w[i - 2] != 0x12000008u)
                continue;
            for (j = i - 1; j > i - OMM_TEST_WINDOW && !test; j--)
                test = is_cmp_imm(w[j]) && imm12(w[j]) == 1 && (w[j + 1] & 0xFF00001Fu) == (0x54000000u | NE);
            if (!test)
                continue;
            a = rn(w[i]), add = 0x91400000u | (o->flag >> 12) << 10 | a;
            for (j = i - 1; j > (i > OMM_SETUP_WINDOW ? i - OMM_SETUP_WINDOW : 0) && (w[j] & 0xFFFFFC1Fu) != add; j--)
                ;
            if ((w[j] & 0xFFFFFC1Fu) == add)
                stores++, o->add = j, o->store = i, o->base = a;
        }
    }
    if (stores != 1)
        return "the sleep byte's store after the power-on reason test not found exactly once";
    if ((entry = frame_entry(t, o->add, PROLOGUE_WINDOW)) == t->n)
        return "the setup function has no frame";

    if (is_saved(o->base) && reaches_within_fn(t, entry, o->add) && !branched_into(t, entry + 1, o->add - entry)) {
        uint32_t holds_x0 = 1u;
        for (size_t i = entry; i < o->add; i++)
            if (is_move_reg(w[i]) && (w[i] >> 31)) {
                if (rd(w[i]) < 31)
                    holds_x0 = (holds_x0 & ~(1u << rd(w[i]))) | (((holds_x0 >> rm(w[i])) & 1u) << rd(w[i]));
            } else {
                holds_x0 &= ~written_regs(w[i]);
            }
        o->sure = (holds_x0 >> rn(w[o->add])) & 1u;
    }

    {
        size_t lo = entry > (1u << 25) ? entry - (1u << 25) + 1 : 2;
        size_t hi = t->n - entry > (1u << 25) ? entry + (1u << 25) : t->n;
        for (size_t i = lo; (i = find_bl(w, i, hi, entry)) < hi; i++) {
            if ((w[i - 2] & 0x9F00001Fu) != 0x90000000u || !is_add_x_imm(w[i - 1], 0, 0, &lo12))
                continue;
            o->object = (pc(i - 2) & ~(uint64_t)0xFFF)
                        + (uint64_t)(sext(((w[i - 2] >> 5) & 0x7FFFFu) << 2 | ((w[i - 2] >> 29) & 3u), 21) * 4096)
                        + lo12;
            callers++;
        }
    }
    if (callers != 1)
        return "the setup's caller with the object's address not found exactly once";
    if (o->object < pc(t->n) || o->object >= (1ULL << 32))
        return "the object's address is outside the module data";
    return o->object % 8 ? "the object's address is not aligned" : NULL;
}

static size_t omm_tv_store(const struct text *t, const struct omm_site *o, unsigned *g_out)
{
    const uint32_t *w = t->w;
    size_t hits = 0, at = t->n;

    for (size_t i = o->add + 3; i < o->store; i++) {
        unsigned g, readers = 0;
        if (store_unsigned(w[i], &g) != 1 || rd(w[i]) != 8 || rn(w[i]) != o->base || g == (o->flag & 0xFFFu)
            || (w[i - 1] != 0x12000008u && w[i - 2] != 0x12000008u && w[i - 3] != 0x12000008u))
            continue;
        size_t lim = t->n > 2 ? t->n - 2 : 0;
        for (size_t j = 0; !readers && (j = find_masked(w, lim, j, 0xFFFFFC1Fu, 0x39400008u | g << 10)) < lim; j++)
            readers = w[j + 1] == (0x3900001Fu | g << 10 | rn(w[j]) << 5)
                      && is_tbz(w[j + 2], 1, 0) && rd(w[j + 2]) == 8;
        if (readers)
            hits++, at = i, *g_out = g;
    }
    return hits == 1 ? at : t->n;
}

int s2dock_resolve_omm(const uint32_t *words, size_t count, struct s2dock_change out[S2DOCK_OMM_CHANGES],
                       uint64_t flag_offsets[2], const char **error)
{
    struct text t = {words, count, NULL};
    struct omm_site o = {0};
    unsigned g = 0;
    size_t tv;
    const char *problem = omm_setup(&t, &o), *note = NULL;

    clear_changes(out, S2DOCK_OMM_CHANGES);
    if (flag_offsets)
        flag_offsets[0] = flag_offsets[1] = 0;
    if (!problem) {
        EMIT(&out[0], "omm_no_sleep_after_charger_power_on", pc(o.store), words[o.store] | 31u);
        if ((tv = omm_tv_store(&t, &o, &g)) == count)
            note = "the TV switch-on byte (omm then skips turning the TV on once)";
        else
            EMIT(&out[1], "omm_tv_on_after_charger_power_on", pc(tv), words[tv] | 31u);
        if (o.sure && flag_offsets) {
            flag_offsets[0] = o.object + o.flag;
            flag_offsets[1] = tv == count ? 0 : o.object + (o.flag & ~0xFFFu) + g;
        }
    }
    if (error)
        *error = problem ? problem : note;
    return problem ? -1 : 0;
}

/* --- nvservices: masks DPCD 0x0E (`TRAINING_AUX_RD_INTERVAL`) to bits 6:0 --- */

#define DP_INTERVAL_UNIT_NS 4000000u

static int move_32(const uint32_t *w, unsigned *reg, uint32_t *value)
{
    unsigned lo;
    *reg = rd(w[0]);
    *value = ((w[0] >> 5) & 0xFFFFu) | ((w[1] >> 5) & 0xFFFFu) << 16;
    return movz_w(w[0], &lo) && (w[1] & 0xFFE0001Fu) == (0x72A00000u | *reg);
}

int s2dock_resolve_nv(const uint32_t *words, size_t count, struct s2dock_change out[S2DOCK_NV_CHANGES],
                      const char **error)
{
    static const struct { const char *name; uint32_t default_ns; } wait[S2DOCK_NV_CHANGES] = {
        {"dp_clock_recovery_wait_mask", 200000u}, {"dp_equalisation_wait_mask", 500000u}};
    struct text t = {words, count, NULL};
    const uint32_t *w = words;
    size_t at[S2DOCK_NV_CHANGES] = {0}, hits[S2DOCK_NV_CHANGES] = {0};
    const char *problem = NULL;

    size_t lim = count > 6 ? count - 6 : 0;

    clear_changes(out, S2DOCK_NV_CHANGES);

    for (size_t p = 2; (p = find_masked(w, lim, p, ~31u, 0x72A00000u | (DP_INTERVAL_UNIT_NS >> 16) << 5)) < lim; p++) {
        size_t i = p - 2;
        unsigned offset, byte, unit_reg, default_reg;
        uint32_t unit, default_ns;
        byte = rd(w[i]);
        if (load_unsigned(w[i], &offset) != 1 || !move_32(w + i + 1, &unit_reg, &unit)
            || unit != DP_INTERVAL_UNIT_NS || unit_reg == byte
            || w[i + 3] != (0x9BA07C00u | unit_reg << 16 | byte << 5 | unit_reg)        /* umull xM, wT, wM */
            || w[i + 4] != enc_cmp(byte, 0)
            || !move_32(w + i + 5, &default_reg, &default_ns) || default_reg != byte
            || w[i + 7] != (0x9A800000u | unit_reg << 16 | EQ << 12 | byte << 5)        /* csel x0, xT, xM, eq */
            || !is_bl(w[i + 8]))
            continue;
        for (int k = 0; k < S2DOCK_NV_CHANGES; k++)
            if (default_ns == wait[k].default_ns)
                hits[k]++, at[k] = i;
    }
    if (hits[0] != 1 || hits[1] != 1)
        problem = "DisplayPort training waits (interval byte x 4 ms) not found exactly once each";
    else if (w[at[0]] != w[at[1]] || branch_target(w[at[0] + 8], pc(at[0] + 8)) != branch_target(w[at[1] + 8], pc(at[1] + 8)))
        problem = "DisplayPort training waits: they differ in the byte they read or the sleep they call";
    else if (branched_into_pair(&t, at[0] + 1, 7, 0, 0, at[1] + 1, 7, 0, 0))
        problem = "DisplayPort training waits: a rewritten instruction is branched to";
    for (int k = 0; !problem && k < S2DOCK_NV_CHANGES; k++)
        EMIT(&out[k], wait[k].name, pc(at[k] + 1),
             0x72001800u | rd(w[at[k]]) << 5 | rd(w[at[k]]), w[at[k] + 1], w[at[k] + 2], w[at[k] + 3]);
    if (error)
        *error = problem;
    return problem ? -1 : 0;
}
