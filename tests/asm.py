# SPDX-License-Identifier: GPL-2.0-or-later
"""Two-pass AArch64 assembler and synthetic test modules for nvservices, omm, eth and usb."""

import struct

EQ, NE, HS, LO, HI, GE = 0, 1, 2, 3, 8, 10
ZR = 31
RET = 0xD65F03C0
NOP = 0xD503201F
FRAME_PUSH = 0xA9BE7BFD   # stp x29, x30, [sp, #-0x20]!
FRAME_POP = 0xA8C27BFD    # ldp x29, x30, [sp], #0x20
STORE_PAIR = 0xA9024FF4   # stp x20, x19, [sp, #0x20]
LOAD_PAIR = 0xA9424FF4    # ldp x20, x19, [sp, #0x20]
LOAD_PAIR_2 = 0xA94157F6  # ldp x22, x21, [sp, #0x10]
LOAD_PAIR_3 = 0xA9435FF8  # ldp x24, x23, [sp, #0x30]
SUB_SP_40 = 0xD10103FF    # sub sp, sp, #0x40
ADD_SP_40 = 0x910103FF    # add sp, sp, #0x40


def _rel(pc: int, to: int, bits: int) -> int:
    return ((to - pc) // 4) & ((1 << bits) - 1)


def enc_movz(rd: int, imm: int, wide: bool = False) -> int: return (wide << 31) | 0x52800000 | (imm << 5) | rd
def enc_movn(rd: int, imm: int) -> int: return 0x12800000 | (imm << 5) | rd
def enc_movk16(rd: int, imm: int, wide: bool = False) -> int: return (wide << 31) | 0x72A00000 | (imm << 5) | rd
def enc_movk32(rd: int, imm: int) -> int: return 0xF2C00000 | (imm << 5) | rd
def enc_mov_reg(rd: int, rm: int, wide: bool = False) -> int: return (wide << 31) | 0x2A0003E0 | (rm << 16) | rd
def enc_add_imm(rd: int, rn: int, imm: int, wide: bool = False, shift12: bool = False) -> int:
    return (wide << 31) | 0x11000000 | (shift12 << 22) | (imm << 10) | (rn << 5) | rd
def enc_sub_imm(rd: int, rn: int, imm: int, wide: bool = False) -> int:
    return (wide << 31) | 0x51000000 | (imm << 10) | (rn << 5) | rd
def enc_cmp_imm(rn: int, imm: int, wide: bool = False) -> int: return (wide << 31) | 0x7100001F | (imm << 10) | (rn << 5)
def enc_cmp_reg(rn: int, rm: int) -> int: return 0x6B00001F | (rm << 16) | (rn << 5)
def enc_b(pc: int, to: int) -> int: return 0x14000000 | _rel(pc, to, 26)
def enc_bl(pc: int, to: int) -> int: return 0x94000000 | _rel(pc, to, 26)
def enc_b_cond(cond: int, pc: int, to: int) -> int: return 0x54000000 | (_rel(pc, to, 19) << 5) | cond
def enc_cbz(rt: int, pc: int, to: int, nonzero: bool = False, wide: bool = False) -> int:
    return (wide << 31) | 0x34000000 | (nonzero << 24) | (_rel(pc, to, 19) << 5) | rt
def enc_tbz(rt: int, bit: int, pc: int, to: int, nonzero: bool = False) -> int:
    return 0x36000000 | (nonzero << 24) | (bit << 19) | (_rel(pc, to, 14) << 5) | rt
def enc_adrp(rd: int, pc: int, target: int) -> int:
    pages = ((target >> 12) - (pc >> 12)) & 0x1FFFFF
    return 0x90000000 | ((pages & 3) << 29) | ((pages >> 2) << 5) | rd
def enc_ldrb(rt: int, rn: int, offset: int) -> int: return 0x39400000 | (offset << 10) | (rn << 5) | rt
def enc_strb(rt: int, rn: int, offset: int) -> int: return 0x39000000 | (offset << 10) | (rn << 5) | rt
def enc_ldrh(rt: int, rn: int, offset: int) -> int: return 0x79400000 | ((offset // 2) << 10) | (rn << 5) | rt
def enc_ldr_w(rt: int, rn: int, offset: int) -> int: return 0xB9400000 | ((offset // 4) << 10) | (rn << 5) | rt
def enc_str_w(rt: int, rn: int, offset: int) -> int: return 0xB9000000 | ((offset // 4) << 10) | (rn << 5) | rt
def enc_ldr_x(rt: int, rn: int, offset: int) -> int: return 0xF9400000 | ((offset // 8) << 10) | (rn << 5) | rt
def enc_stp_x(rt1: int, rt2: int, rn: int, offset: int) -> int:
    return 0xA9000000 | (((offset // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt1
def enc_ldp_x(rt1: int, rt2: int, rn: int, offset: int) -> int:
    return 0xA9400000 | (((offset // 8) & 0x7F) << 15) | (rt2 << 10) | (rn << 5) | rt1
def enc_and_low_bits(rd: int, rn: int, bits: int) -> int: return 0x12000000 | ((bits - 1) << 10) | (rn << 5) | rd
def enc_ubfx(rd: int, rn: int, lsb: int, width: int) -> int:
    return 0x53000000 | (lsb << 16) | ((lsb + width - 1) << 10) | (rn << 5) | rd


def jmp(to: str, off: int = 0): return lambda pc, L: enc_b(pc, L[to] + off)
def call(to: str): return lambda pc, L: enc_bl(pc, L[to])
def jcc(cond: int, to: str): return lambda pc, L: enc_b_cond(cond, pc, L[to])
def cbz(rt: int, to: str, nonzero: bool = False, wide: bool = False):
    return lambda pc, L: enc_cbz(rt, pc, L[to], nonzero=nonzero, wide=wide)
def tbz(rt: int, bit: int, to: str, nonzero: bool = False, off: int = 0):
    return lambda pc, L: enc_tbz(rt, bit, pc, L[to] + off, nonzero=nonzero)


class Asm:
    """Two-pass assembler: items are words, labels, or functions of (pc, labels)."""

    def __init__(self):
        self.items = []
        self.labels = {}

    def label(self, name: str):
        self.labels[name] = len(self.items) * 4

    def add(self, *items):
        self.items.extend(items)

    def nops(self, count: int):
        self.items.extend([NOP] * count)

    def zeros(self, count: int):
        self.items.extend([0] * count)

    def assemble(self) -> bytes:
        words = [item(i * 4, self.labels) if callable(item) else item for i, item in enumerate(self.items)]
        return struct.pack(f"<{len(words)}I", *words)


def _check_opts(defaults: dict, options: dict) -> dict:
    unknown = set(options) - set(defaults)
    assert not unknown, unknown
    return {**defaults, **options}


def _dp_training_wait(byte: int, unit: int, base: int, offset: int, default_ns: int) -> list:
    return [
        enc_ldrb(byte, base, offset),
        enc_movz(unit, 4_000_000 & 0xFFFF), enc_movk16(unit, 4_000_000 >> 16),
        0x9BA07C00 | (unit << 16) | (byte << 5) | unit,          # umull xU, wB, wU
        enc_cmp_imm(byte, 0),
        enc_movz(byte, default_ns & 0xFFFF), enc_movk16(byte, default_ns >> 16),
        0x9A800000 | (unit << 16) | (EQ << 12) | (byte << 5),    # csel x0, xB, xU, eq
        call("sleep"),
    ]


def synthetic_nv(**options) -> tuple[bytes, dict[str, int]]:
    """Synthetic nvservices text segment with the two DP link-training waits."""
    opt = _check_opts({
        "clock_recovery_copies": 1, "equalisation": True,
        "other_byte": False, "other_sleep": False, "jump_into_wait": False,
    }, options)

    asm = Asm()
    asm.nops(8)
    for name in ("sleep", "sleep_other"):
        asm.label(name)
        asm.add(RET)
    asm.add(FRAME_PUSH)
    for copy in range(opt["clock_recovery_copies"]):
        asm.label(f"clock_recovery{copy}")
        asm.add(*_dp_training_wait(10, 11, 21, 0x3B0, 200_000), NOP)
    asm.add(*_dp_training_wait(10, 11, 21, 0x3B0, 300_000), NOP)
    if opt["equalisation"]:
        asm.label("equalisation")
        wait = _dp_training_wait(10, 11, 21, 0x3B4 if opt["other_byte"] else 0x3B0, 500_000)
        if opt["other_sleep"]:
            wait[-1] = call("sleep_other")
        asm.add(*wait)
    asm.add(RET)
    if opt["jump_into_wait"]:
        asm.add(jmp("equalisation", 16))
    asm.nops(8)
    return asm.assemble(), asm.labels


def synthetic_omm(**options) -> tuple[bytes, dict[str, int]]:
    """Synthetic omm text segment with AC-OK sleep and TV switch-on flag stores."""
    opt = _check_opts({
        "object": 0x12280, "flag": 0x2345, "tv_off": 0x344,
        "getters": 1, "stores": 1, "callers": 1, "tv_reader": True,
        "save_x0": False, "clobber_x0": False, "clobber_copy": False, "clobber_insn": None, "unsaved_base": False,
    }, options)

    obj, flag, tv_off = opt["object"], opt["flag"], opt["tv_off"]
    base = 9 if opt["unsaved_base"] else 22
    asm = Asm()
    asm.nops(16)
    asm.label("helper")
    asm.add(RET)

    for _ in range(opt["getters"]):
        asm.add(enc_movz(8, flag), 0x38686808, enc_mov_reg(0, ZR), enc_strb(8, 1, 0), RET)

    if opt["tv_reader"]:
        asm.label("tv_reader")
        asm.add(enc_ldrb(8, 19, tv_off), enc_strb(ZR, 19, tv_off), tbz(8, 0, "tv_skip", nonzero=True), NOP)
        asm.label("tv_skip")
        asm.add(RET)

    asm.nops(20)
    for copy in range(opt["stores"]):
        asm.label(f"setup{copy}")
        asm.add(FRAME_PUSH)
        src = 0
        if opt["save_x0"]:
            src = 21
            asm.add(enc_mov_reg(src, 0, wide=True), call("helper"))
        elif opt["clobber_x0"]:
            asm.add(call("helper"))
        elif opt["clobber_insn"] is not None:
            asm.add(opt["clobber_insn"])
        elif opt["clobber_copy"]:
            src = 8
            asm.add(enc_mov_reg(src, 0, wide=True), call("helper"))
        asm.add(enc_add_imm(base, src, flag >> 12, wide=True, shift12=True))
        asm.nops(4)
        asm.add(enc_and_low_bits(8, 0, 1))
        asm.label(f"tv_store{copy}")
        asm.add(enc_strb(8, base, tv_off))
        asm.nops(4)
        asm.add(enc_cmp_imm(10, 1), jcc(NE, f"no_sleep{copy}"), enc_and_low_bits(8, 0, 1))
        asm.label(f"sleep_store{copy}")
        asm.add(enc_strb(8, base, flag & 0xFFF))
        asm.label(f"no_sleep{copy}")
        asm.add(FRAME_POP, RET)

    for _ in range(opt["callers"]):
        asm.add(
            lambda pc, L: enc_adrp(0, pc, obj & ~0xFFF),
            enc_add_imm(0, 0, obj & 0xFFF, wide=True),
            call("setup0") if opt["stores"] else NOP,
            RET,
        )
    asm.nops(8)
    return asm.assemble(), asm.labels


def _eth_filter(vid: int, pid: int, flags: int = 3) -> list[int]:
    return [enc_movz(0, flags, wide=True), enc_movk16(0, vid, wide=True), enc_mov_reg(1, ZR, wide=True), enc_movk32(0, pid), RET]


def synthetic_eth(**options) -> tuple[bytes, dict[str, int]]:
    """Synthetic eth text segment with 057E:201B filter and query wrapper."""
    opt = _check_opts({
        "filter_201b_copies": 1, "already_has_2065": False, "other_vid_201b": False,
        "query_copies": 1, "no_stack_caller": False, "bad_nonnull_helper": False,
        "bad_abort_stubs": False, "abort_mismatch": False, "jump_into_query": False,
    }, options)

    asm = Asm()
    asm.nops(8)
    for name in ("abort_fn", "abort_other"):
        asm.label(name)
        asm.add(FRAME_PUSH, RET)
    asm.label("nonnull_fn")
    asm.add(*(enc_movz(0, 1), RET) if opt["bad_nonnull_helper"] else (enc_cmp_imm(0, 0, wide=True), 0x1A9F07E0, RET))

    for _ in range(opt["filter_201b_copies"]):
        asm.add(*_eth_filter(0x057E, 0x201B))
    asm.add(*_eth_filter(0x0BDA, 0x8153))
    if opt["already_has_2065"]:
        asm.add(*_eth_filter(0x057E, 0x2065))
    if opt["other_vid_201b"]:
        asm.add(*_eth_filter(0x0B95, 0x201B))

    asm.label("scan_caller")
    asm.add(
        SUB_SP_40, enc_stp_x(0, 1, 31, 0x10),
        enc_add_imm(4, 31, 0x18 if opt["no_stack_caller"] else 0x10, wide=True),
        call("query0") if opt["query_copies"] else NOP,
        ADD_SP_40, RET,
    )

    r_ctx, r_count, r_buf, r_size, r_filter, r_ref = 23, 19, 25, 26, 22, 27
    for copy in range(opt["query_copies"]):
        pfx = f"query{copy}"
        asm.label(pfx)
        asm.add(
            SUB_SP_40, STORE_PAIR, enc_mov_reg(10, 7, wide=True), enc_movz(11, 0x920),
            enc_mov_reg(r_filter, 4, wide=True), enc_mov_reg(r_size, 3, wide=True),
            enc_mov_reg(r_buf, 2, wide=True), enc_mov_reg(r_ctx, 0, wide=True),
            enc_mov_reg(r_count, 1, wide=True), 0x8B0B0000 | r_ref,
        )
        asm.label(f"{pfx}_lock")
        asm.add(
            0x885FFC00 | (r_ref << 5) | 11, enc_add_imm(11, 11, 1),
            0x880C7C00 | 0x8000 | (r_ref << 5) | 11, cbz(12, f"{pfx}_lock", nonzero=True),
        )
        asm.label(f"{pfx}_check")
        for idx, reg in enumerate((r_buf, r_filter, r_count)):
            asm.add(enc_mov_reg(0, reg, wide=True), call("nonnull_fn"), tbz(0, 0, f"{pfx}_abort", off=4 * idx))
        asm.add(
            enc_stp_x(r_buf, r_size, 31, 0), enc_movz(12, 0x918),
            0x386C6800 | (r_ctx << 5) | 12, enc_cmp_imm(12, 1), jcc(NE, f"{pfx}_not_init"),
            enc_ldr_x(0, r_ctx, 0x910), enc_mov_reg(3, r_filter, wide=True),
            enc_add_imm(2, 31, 0, wide=True), enc_mov_reg(1, r_count, wide=True),
            enc_ldr_x(13, 0, 0), enc_ldr_x(13, 13, 0x30), 0xD63F0000 | (13 << 5), jmp(f"{pfx}_unlock"),
        )
        asm.label(f"{pfx}_not_init")
        asm.add(enc_movz(0, 0x8C))
        asm.label(f"{pfx}_unlock")
        asm.add(
            0x885FFC00 | (r_ref << 5) | 11, enc_sub_imm(11, 11, 1),
            0x880C7C00 | 0x8000 | (r_ref << 5) | 11, cbz(12, f"{pfx}_unlock", nonzero=True),
            LOAD_PAIR, ADD_SP_40, NOP if opt["bad_abort_stubs"] else RET,
        )
        asm.label(f"{pfx}_abort")
        last_ab = "abort_other" if opt["abort_mismatch"] else "abort_fn"
        asm.add(call("abort_fn"), call("abort_fn"), call(last_ab))

    if opt["jump_into_query"]:
        asm.add(jmp("query0_check", 8))
    asm.nops(8)
    return asm.assemble(), asm.labels


def _unplug_check_7(temp: int, after_label: str, abort_label: str) -> list:
    return [
        enc_and_low_bits(temp, 0, 9), enc_cmp_imm(temp, 0x86), jcc(NE, after_label),
        enc_ubfx(temp, 0, 9, 13), enc_sub_imm(temp, temp, 0x203), enc_cmp_imm(temp, 4), jcc(LO, abort_label),
    ]


def _even_no_reply(temp: int, ok_label: str, abort_label: str, slot_off: int = 0x18) -> list:
    return [
        enc_and_low_bits(temp, 0, 9), enc_cmp_imm(temp, 0x86), lambda pc, L: enc_b_cond(NE, pc, pc + 24),
        0x53097C00 | temp, 0x121F2C00 | (temp << 5) | temp,
        enc_sub_imm(temp, temp, 600), enc_cmp_imm(temp, 50), jcc(LO, ok_label),
        enc_str_w(0, 29, slot_off), cbz(0, abort_label, nonzero=True),
    ]


def _dock_fw_gate(state_reg: int, skip_label: str) -> list:
    return [
        enc_ldr_w(10, state_reg, 0x108), enc_movz(11, 0x0210), enc_movk16(11, 0x01D6),
        enc_cmp_reg(10, 11), jcc(LO, skip_label),
    ]


def synthetic_usb(**options) -> tuple[bytes, dict[str, int]]:
    """Synthetic usb text segment exercising all 18 required and optional patches."""
    opt = _check_opts({
        "identity": True, "status": True, "vdm_led": True, "vdm_recv": True,
        "sleep": True, "wake": True, "wake_plug": True, "dock_again": True,
        "no_startup_pad": False, "usb_switches": True, "hub_pd_reg": 22,
        "hub_shrink_wrap": False, "no_end_pad": False, "pins_overlap_status": False,
        "cradle_clobber": None,
    }, options)

    asm = Asm()
    asm.add(NOP, 0x14000000)
    asm.label("startup_pad")
    asm.nops(6) if opt["no_startup_pad"] else asm.zeros(8)

    for helper in ("send_cmd", "write_block", "helper_lock", "helper_unlock",
                   "helper_memset", "helper_abort", "helper_read", "helper_signal", "helper_wait"):
        asm.label(helper)
        asm.add(RET)

    # 1. Identity check (out[0])
    if opt["identity"]:
        asm.label("identity")
        asm.add(
            enc_movz(10, 0x2003), enc_cmp_reg(2, 10), jcc(EQ, "id_accept"),
            enc_movz(10, 0x2014), enc_cmp_reg(2, 10), jcc(NE, "id_reject"),
        )
        asm.label("id_accept")
        asm.add(NOP, RET)
        asm.label("id_reject")
        asm.add(NOP, RET)

    # 2. Status builder (out[16..17]): pid_offset = 0x21a, state_offset = 0x200
    if opt["status"]:
        asm.add(enc_ldr_w(21, 1, 0x218), NOP)
        asm.label("status")
        asm.add(
            enc_movn(12, 0x2002), 0x0B400000 | (16 << 10) | (21 << 16) | (12 << 5) | 12,
            enc_cmp_imm(12, 0x11), jcc(HI, "status_unknown"), NOP,
            cbz(12, "status_cradle"), enc_cmp_imm(12, 0x11), jcc(NE, "status_unknown"),
            enc_mov_reg(3, ZR), LOAD_PAIR if opt["pins_overlap_status"] else NOP,
        )
        asm.label("status_unknown")
        asm.add(RET if opt["pins_overlap_status"] else NOP, RET)
        asm.label("status_cradle")
        asm.add(enc_ldr_w(13, 1, 0x200), RET)

    # 3. Vendor-query gate (out[1]) + read wrapper `send_read`
    asm.label("queries")
    asm.add(
        FRAME_PUSH, STORE_PAIR, enc_mov_reg(21, 0, wide=True),
        enc_add_imm(1, 21, 0x200, wide=True), enc_movz(2, 4),
        enc_mov_reg(3, ZR, wide=True), enc_movz(4, 0x16),
        enc_movz(22, 0xB486), enc_movk16(22, 4),
    )
    asm.label("queries_call")
    asm.add(
        call("send_read"), enc_and_low_bits(9, 0, 22), enc_cmp_reg(9, 22), jcc(NE, "queries_range"),
        enc_mov_reg(0, ZR), LOAD_PAIR, FRAME_POP, RET,
    )
    asm.label("queries_range")
    asm.add(
        enc_and_low_bits(9, 0, 9), enc_cmp_imm(9, 0x86), jcc(NE, "queries_ok"),
        enc_ubfx(9, 0, 9, 13), enc_sub_imm(9, 9, 600), enc_cmp_imm(9, 50), jcc(HS, "queries_ok"),
        enc_mov_reg(0, ZR), LOAD_PAIR, FRAME_POP, RET,
    )
    asm.label("queries_ok")
    asm.add(RET)
    asm.label("send_read")
    asm.add(enc_mov_reg(5, 4), enc_mov_reg(4, ZR), jmp("vdm_query"))

    # 4. DisplayPort pin check (out[2])
    pins_ep = (enc_mov_reg(3, ZR), LOAD_PAIR, RET) if opt["pins_overlap_status"] else (LOAD_PAIR_2, LOAD_PAIR, RET)
    if not opt["pins_overlap_status"]:
        asm.label("pins_copy")
        asm.add(*pins_ep)
    asm.label("dp_enter")
    asm.add(SUB_SP_40, STORE_PAIR, enc_movz(3, 0x3131), call("send_cmd"), tbz(11, 19, "pins_ok", nonzero=True))
    asm.label("pins_site")
    asm.add(enc_movz(0, 0x2086), *pins_ep)
    asm.label("pins_ok")
    asm.add(enc_movz(20, 0x806), tbz(11, 18, "pins_cfg"), NOP)
    asm.label("pins_cfg")
    asm.add(enc_movz(3, 0x3636), call("send_cmd"), RET)

    # 5. VDM request function + SendCradleVdm (out[3..4])
    asm.label("vdm_query")
    if not opt["vdm_led"]:
        asm.add(RET)
    else:
        asm.add(
            0xD10203FF, enc_stp_x(29, 30, 31, 0x20),
            enc_stp_x(20, 19, 31, 0x30), enc_stp_x(22, 21, 31, 0x40),
            enc_stp_x(24, 23, 31, 0x50), enc_stp_x(26, 25, 31, 0x60),
            enc_add_imm(29, 31, 0x20, wide=True), enc_mov_reg(10, 7, wide=True),
            enc_mov_reg(20, 0, wide=True), enc_mov_reg(21, 1, wide=True),
            enc_mov_reg(22, 2, wide=True), enc_mov_reg(23, 3, wide=True),
            enc_mov_reg(24, 4), enc_mov_reg(25, 5),
            enc_movz(26, 0xB486), enc_movk16(26, 4), call("helper_lock"),
        )
        asm.label("vdm_gate")
        asm.add(
            enc_mov_reg(0, 20, wide=True), enc_mov_reg(1, ZR, wide=True),
            enc_movz(2, 4), enc_movz(3, 0x1616), call("send_cmd"),
            *_unplug_check_7(14, "vdm_post_1616", "vdm_unlock"),
        )
        asm.label("vdm_post_1616")
        asm.add(
            enc_str_w(0, 31, 0x18), cbz(0, "vdm_abort_1616", nonzero=True),
            enc_add_imm(1, 29, 0x54, wide=True), enc_add_imm(2, 29, 0x50, wide=True),
            0x790003BF | ((0x54 // 2) << 10), 0xB90003BF | ((0x50 // 4) << 10),
            enc_mov_reg(0, 20, wide=True), enc_mov_reg(3, 23, wide=True),
            enc_mov_reg(4, 24), enc_mov_reg(5, 25), call("send_cradle"),
            enc_and_low_bits(14, 0, 9), *([NOP] * 8),
            jcc(EQ, "vdm_zero"), tbz(14, 0, "vdm_zero", nonzero=True), enc_ldrh(14, 29, 0x54),
        )
        asm.label("vdm_zero")
        asm.add(
            cbz(21, "vdm_unlock", wide=True), enc_mov_reg(0, 21, wide=True),
            enc_mov_reg(1, ZR, wide=True), enc_mov_reg(2, 22, wide=True), call("helper_memset"),
        )
        asm.label("vdm_unlock")
        asm.add(
            enc_mov_reg(0, 20, wide=True), call("helper_unlock"),
            enc_mov_reg(0, 26), enc_add_imm(31, 31, 0x80, wide=True), RET,
        )
        asm.label("vdm_abort_1616")
        asm.add(RET)

        cradle_ep = (
            enc_ldp_x(24, 23, 31, 0x30), enc_ldp_x(22, 21, 31, 0x20), enc_ldr_x(20, 31, 0x18),
            enc_ldp_x(29, 30, 31, 0x40), enc_add_imm(31, 31, 0x50, wide=True), RET,
        )
        asm.label("send_cradle")
        asm.add(
            0xD10143FF, enc_mov_reg(10, 7, wide=True), enc_mov_reg(20, 0, wide=True), enc_mov_reg(21, 1, wide=True),
            enc_mov_reg(22, 4), enc_mov_reg(23, 5), enc_movz(24, 0x120),
            enc_ldr_w(8, 3, 0), enc_str_w(8, 31, 0x10),
            cbz(8, "cradle_body", nonzero=True), enc_movz(0, 0x2886),
        )
        asm.label("cradle_ep")
        asm.add(*cradle_ep)
        asm.label("cradle_body")
        asm.nops(5)
        asm.add(enc_mov_reg(0, 20, wide=True), enc_movz(3, 0x60), opt["cradle_clobber"] or NOP)
        asm.label("cradle_led_site")
        asm.add(
            0xB8695800 | (20 << 5) | 8, 0xD37EF502, call("write_block"),
            enc_and_low_bits(8, 0, 9), enc_ubfx(9, 0, 9, 13), enc_sub_imm(9, 9, 0x203),
            enc_cmp_imm(8, 0x86), 0x7A440922, jcc(LO, "cradle_ep"),
            enc_str_w(0, 29, 0x10), cbz(0, "cradle_ab1", nonzero=True),
            enc_mov_reg(0, 20, wide=True), enc_mov_reg(1, 21, wide=True),
            enc_movz(2, 4), enc_movz(3, 0x1111), call("send_cmd"),
            *_unplug_check_7(8, "cradle_after_1111", "cradle_ep"),
        )
        asm.label("cradle_after_1111")
        asm.add(
            enc_str_w(0, 29, 0x10), cbz(0, "cradle_ab2", nonzero=True),
            enc_cmp_imm(22, 1), jcc(NE, "cradle_ep"),
            enc_cmp_imm(23, 0x1A), jcc(NE, "cradle_ep"),
            enc_mov_reg(0, ZR), enc_movz(9, 1), 0x38206800 | (24 << 16) | (20 << 5) | 9,
            *cradle_ep,
        )
        for ab in ("cradle_ab1", "cradle_ab2"):
            asm.label(ab)
            asm.add(enc_add_imm(0, 29, 0x10, wide=True), call("helper_abort"))

    # 6. VDM receive thread dispatch (out[5])
    if opt["vdm_recv"]:
        asm.label("recv_loop")
        asm.add(NOP, enc_add_imm(1, 31, 0, wide=True), enc_movz(2, 0x10), NOP, NOP, call("helper_read"))
        asm.label("recv_site")
        asm.add(
            enc_ldrb(8, 31, 1), enc_mov_reg(20, 0, wide=True), enc_mov_reg(21, 1, wide=True),
            tbz(8, 7, "recv_sig", nonzero=True),
            enc_ldr_w(9, 31, 4), 0x53107D29, enc_cmp_imm(9, 0x15), jcc(NE, "recv_unstruct"),
            enc_movz(22, 1), enc_movz(23, 2), jmp("recv_sig"),
        )
        asm.label("recv_unstruct")
        asm.add(
            0xB8697B09, enc_mov_reg(22, 2, wide=True), enc_mov_reg(23, 3, wide=True),
            enc_cmp_imm(9, 1), jcc(NE, "recv_loop"),
        )
        asm.label("recv_sig")
        asm.add(NOP, call("helper_signal"), RET)

    # 7. Sleep DisplayPort exit (out[6..7])
    if opt["sleep"]:
        asm.label("sleep_fn")
        asm.add(
            SUB_SP_40, *_dock_fw_gate(22, "sleep_done"),
            enc_mov_reg(0, 22, wide=True), enc_mov_reg(4, ZR), enc_movz(5, 0x20), call("vdm_query"),
            *_even_no_reply(10, "sleep_done", "sleep_ab1"),
            enc_mov_reg(0, 22, wide=True), enc_movz(4, 1), enc_movz(5, 0x1C), call("vdm_query"),
            *_even_no_reply(10, "sleep_done", "sleep_ab2"),
        )
        asm.label("sleep_done")
        asm.add(ADD_SP_40, RET)
        for ab in ("sleep_ab1", "sleep_ab2"):
            asm.label(ab)
            asm.add(enc_add_imm(0, 29, 0x18, wide=True), call("helper_abort"))

    # 8. Wake DisplayPort re-entry (out[8..10])
    if opt["wake"]:
        wake_ep = (LOAD_PAIR_3, LOAD_PAIR_2, LOAD_PAIR, ADD_SP_40, RET)
        asm.label("wake_copy")
        asm.add(*wake_ep)
        asm.label("wake_fn")
        asm.add(
            SUB_SP_40, *_dock_fw_gate(22, "wake_done"),
            enc_ldrb(10, 22, 0x120), tbz(10, 0, "wake_done", nonzero=True),
            enc_mov_reg(0, 22, wide=True), enc_mov_reg(4, ZR), enc_movz(5, 0x1C), call("vdm_query"),
            *_even_no_reply(10, "wake_done", "wake_ab"),
        )
        asm.label("wake_done")
        asm.add(enc_mov_reg(0, 22, wide=True), call("helper_signal"), *wake_ep)
        asm.label("wake_ab")
        asm.add(enc_add_imm(0, 29, 0x18, wide=True), call("helper_abort"))

    # 9. Full wake after plug alert (out[11])
    if opt["wake_plug"]:
        plug_ep = (LOAD_PAIR_2, LOAD_PAIR, FRAME_POP, RET)
        asm.label("wake_plug_fn")
        asm.add(
            FRAME_PUSH, 0x38696800 | (21 << 5) | 8, enc_cmp_imm(8, 1), jcc(NE, "wake_plug_main"),
            enc_movz(10, 0x240), 0x8B0A0000 | (21 << 5) | 0, call("helper_wait"),
            0x38296800 | (21 << 5) | ZR, *plug_ep,
        )
        asm.label("wake_plug_main")
        asm.add(NOP, call("helper_signal"), *plug_ep)

    # 10. Re-dock while already host (out[12..13])
    if opt["dock_again"]:
        asm.label("dr_swap_fn")
        asm.add(
            FRAME_PUSH, enc_ldrh(8, 21, 0x30), 0x12170108, enc_cmp_imm(8, 0x200), jcc(NE, "dr_swap_do"),
        )
        asm.label("dr_swap_already")
        asm.add(enc_add_imm(0, 0, 0x600), LOAD_PAIR_2, LOAD_PAIR, FRAME_POP, RET)
        asm.label("dr_swap_do")
        asm.add(NOP, enc_movz(3, 0x1818), call("send_cmd"), FRAME_POP, RET)

    # 11. Hub timer USB switches (out[14..15]), parameterised on `hub_pd_reg` (default x22 != x19).
    if opt["usb_switches"]:
        pd = opt["hub_pd_reg"]
        asm.label("hub_timer")
        asm.add(FRAME_PUSH, enc_ldr_w(8, pd, 0x20), enc_cmp_imm(8, 0xC9A))
        asm.label("hub_hook")
        asm.add(
            jcc(LO, "hub_out"), enc_ldr_w(9, pd, 0x24), enc_ldr_w(8, pd, 0x28),
            enc_cmp_reg(9, 8), jcc(GE, "hub_out"),
            enc_add_imm(9, 9, 1), enc_cmp_reg(9, 8), enc_str_w(9, pd, 0x24),
        )
        asm.label("hub_out")
        asm.add(*(RET,) if opt["hub_shrink_wrap"] else (FRAME_POP, RET))

    if opt["no_end_pad"]:
        rem = (-len(asm.assemble()) // 4) % (0x1000 // 4)
        asm.nops(rem or (0x1000 // 4))
    else:
        asm.zeros(36)
    return asm.assemble(), asm.labels
