# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for runtime/resolver/resolve.c via s2dock.resolver."""

import hashlib
import os
import random
import struct
import unittest
from pathlib import Path

from s2dock import resolver
from s2dock.nso import Nso

import asm
from asm import synthetic_eth, synthetic_nv, synthetic_omm, synthetic_usb

# SHA-256 of what each fw 22.1.0 module must resolve to (see `digest`). Stored as a
# digest so that no instruction of the firmware is in this repository.
EXPECTED = {
    "usb": "45caf257eeb10d253a72a74cca3cbde045265658f03340ecfbb64410b0a8d815",
    "eth": "e548494db3b148daed812ae3fd2eb90a941f29f41f7fa854977662132c1d43a4",
    "nvservices": "332a5a26dbdec9d584339cd68b7a60721a467c6f1519a2a4d6d60030a65b58ba",
    "omm": "1d821af09eebf113242d2cd56967951b65e6ca49fb2f6529d8e5697eb31df878",
}
OPTIONAL = ("vdm_", "sleep_", "wake_", "dock_again_", "usb_switches_", "omm_tv_")
TITLES = {
    "0100000000000006": "usb",
    "0100000000000046": "eth",
    "0100000000000019": "nvservices",
    "0100000000000045": "omm",
}
DUMPS = Path(os.environ.get("S2DOCK_DUMPS", Path(__file__).resolve().parents[2] / "s2dock-dumps")) / "sysmods-22.1.0"


def setUpModule():
    if not resolver.find_compiler():
        raise unittest.SkipTest("no C compiler")


def words(data: bytes) -> list[int]:
    return list(struct.unpack(f"<{len(data) // 4}I", data))


def digest(changes) -> str:
    return hashlib.sha256("\n".join(f"{c.name} {c.offset:x} {c.after.hex(' ')}" for c in changes).encode()).hexdigest()


class ResolverTest(unittest.TestCase):
    def test_nvservices_training_waits(self):
        text, at = synthetic_nv()
        cr, eq = resolver.resolve_text(text, "nvservices")
        self.assertEqual((cr.name, cr.offset), ("dp_clock_recovery_wait_mask", at["clock_recovery0"] + 4))
        self.assertEqual((eq.name, eq.offset), ("dp_equalisation_wait_mask", at["equalisation"] + 4))
        for change in (cr, eq):
            self.assertEqual(words(change.after), [0x7200194A, *words(change.before)[:3]])  # ands w10, w10, #0x7f
            self.assertEqual(words(change.before)[3], asm.enc_cmp_imm(10, 0))
        found = "not found exactly once each"
        for options, reason in (
            ({"clock_recovery_copies": 2}, found),
            ({"clock_recovery_copies": 0}, found),
            ({"equalisation": False}, found),
            ({"other_byte": True}, "differ in the byte they read or the sleep they call"),
            ({"other_sleep": True}, "differ in the byte they read or the sleep they call"),
            ({"jump_into_wait": True}, "a rewritten instruction is branched to"),
        ):
            with self.subTest(options=options), self.assertRaisesRegex(resolver.ResolveError, reason):
                resolver.resolve_text(synthetic_nv(**options)[0], "nvservices")
        for target in resolver.TARGETS:
            for other in (b"", bytes(4), bytes(64), *([text] if target != "nvservices" else [])):
                with self.assertRaises(resolver.ResolveError):
                    resolver.resolve_text(other, target)

    def test_eth_cradle_lan_fallback(self):
        text, at = synthetic_eth()
        check, retry = resolver.resolve_text(text, "eth")
        self.assertEqual((check.name, check.offset, len(check.after)), ("eth_query_check_dock_lan", at["query0_check"], 84))
        self.assertEqual((retry.name, retry.offset, len(retry.after)), ("eth_query_retry_switch2_dock", at["query0_abort"], 12))
        self.assertEqual(words(retry.after)[:2], [asm.enc_movz(9, 0x2065), 0x79000809 | (22 << 5)])
        for options, reason in (
            ({"filter_201b_copies": 0}, "cradle LAN filter"),
            ({"filter_201b_copies": 2}, "cradle LAN filter"),
            ({"already_has_2065": True}, "already listed"),
            ({"other_vid_201b": True}, "another vendor filter"),
            ({"query_copies": 0}, "query wrapper not found"),
            ({"query_copies": 2}, "query wrapper not found"),
            ({"no_stack_caller": True}, "no stack-filter scan caller"),
            ({"bad_nonnull_helper": True}, "pointer-check helper"),
            ({"bad_abort_stubs": True}, "cold abort stubs"),
            ({"abort_mismatch": True}, "abort target mismatch"),
            ({"jump_into_query": True}, "branched to"),
        ):
            with self.subTest(options=options), self.assertRaisesRegex(resolver.ResolveError, reason):
                resolver.resolve_text(synthetic_eth(**options)[0], "eth")

    def test_omm_boot_sleep_and_clobber_checks(self):
        for save_x0 in (False, True):
            text, at = synthetic_omm(save_x0=save_x0)
            res = resolver.resolve_detailed(text, "omm")
            self.assertIsNone(res.left_out)
            self.assertEqual(res.omm_bytes, (0x12280 + 0x2345, 0x12280 + 0x2000 + 0x344))
            self.assertEqual(
                [(c.name, c.offset) for c in res.changes],
                [("omm_no_sleep_after_charger_power_on", at["sleep_store0"]),
                 ("omm_tv_on_after_charger_power_on", at["tv_store0"])],
            )
            for c in res.changes:
                (before,), (after,) = struct.unpack("<I", c.before), struct.unpack("<I", c.after)
                self.assertEqual(after, before | 31)

        # Missing TV reader leaves out only the TV switch-on store.
        no_tv, _ = synthetic_omm(tv_reader=False)
        res_no_tv = resolver.resolve_detailed(no_tv, "omm")
        self.assertEqual([c.name for c in res_no_tv.changes], ["omm_no_sleep_after_charger_power_on"])
        self.assertIn("TV switch-on byte", res_no_tv.left_out)
        self.assertEqual(res_no_tv.omm_bytes, (0x12280 + 0x2345, None))

        # Clobbered x0 / caller-saved copy / NEON writeback / inline svc / unsaved base: omm_bytes is None.
        for opt in (
            {"clobber_x0": True}, {"clobber_copy": True}, {"unsaved_base": True},
            {"clobber_insn": 0x4C9F7402}, {"clobber_insn": 0xD4000521}, {"clobber_insn": 0xA94203F4},
        ):
            with self.subTest(opt=opt):
                res_clob = resolver.resolve_detailed(synthetic_omm(**opt)[0], "omm")
                self.assertEqual((len(res_clob.changes), res_clob.omm_bytes), (2, None))

        for options, reason in (
            ({"getters": 0}, "request handler"),
            ({"getters": 2}, "request handler"),
            ({"stores": 0}, "store after the power-on reason test"),
            ({"callers": 0}, "caller with the object's address"),
            ({"object": 0x12284}, "not aligned"),
            ({"object": 0x100}, "outside the module data"),
            ({"object": -0x2000}, "outside the module data"),
        ):
            with self.subTest(options=options), self.assertRaisesRegex(resolver.ResolveError, reason):
                resolver.resolve_text(synthetic_omm(**options)[0], "omm")

    def test_usb_all_sites_and_optional_groups(self):
        text, _ = synthetic_usb()  # uses hub_pd_reg=x22 (!= x19)
        res = resolver.resolve_detailed(text, "usb")
        self.assertEqual(len(res.changes), 18)
        self.assertIsNone(res.left_out)

        # Text larger than the 1 MiB branch-target bitmap falls back to linear scanning seamlessly,
        # while usb_switches gracefully leaves itself out when end-of-.text exceeds b.cond's 1 MiB range.
        large = text + bytes(0x101000 - len(text))
        res_large = resolver.resolve_detailed(large, "usb")
        self.assertEqual(len(res_large.changes), 16)
        self.assertIn("a branch does not reach", res_large.left_out)
        self.assertEqual(
            [(c.name, c.offset) for c in res_large.changes],
            [(c.name, c.offset) for c in res.changes if not c.name.startswith("usb_switches_")],
        )

        # Shrink-wrapped hub timer return (bare `ret` without restoring x30) is safely skipped.
        for opt, expected_sub in (
            ({"hub_shrink_wrap": True}, "old-firmware return"),
            ({"hub_pd_reg": 8}, "old-firmware return"),
            ({"no_end_pad": True}, "no room at the end"),
            ({"no_startup_pad": True}, "no room in the padding"),
        ):
            with self.subTest(opt=opt):
                sub_res = resolver.resolve_detailed(synthetic_usb(**opt)[0], "usb")
                self.assertEqual(len(sub_res.changes), 16)
                self.assertIn(expected_sub, sub_res.left_out)

        # vdm_recv failure skips out[3..5] without needlessly disabling usb_switches (write_fn is known).
        res_no_recv = resolver.resolve_detailed(synthetic_usb(vdm_recv=False)[0], "usb")
        self.assertEqual(len(res_no_recv.changes), 15)
        self.assertTrue(any(c.name == "usb_switches_switch2_dock" for c in res_no_recv.changes))

        # Clobbering x0, w3, or saved st_reg before block-write rejects SendCradleVdm (and skips usb_switches).
        for insn in (asm.enc_movz(0, 0), asm.enc_movz(3, 0x10), asm.enc_movz(20, 0)):
            res_clob = resolver.resolve_detailed(synthetic_usb(cradle_clobber=insn)[0], "usb")
            self.assertEqual(len(res_clob.changes), 13)
            self.assertIn("outgoing register 0x60 setup not verified", res_clob.left_out)

        # Sleep failure skips sleep, wake, and wake_after_plug together.
        res_no_sleep = resolver.resolve_detailed(synthetic_usb(sleep=False)[0], "usb")
        self.assertEqual(len(res_no_sleep.changes), 12)

        # All four optional groups failing simultaneously fit in left_out without mid-word truncation.
        res_min = resolver.resolve_detailed(
            synthetic_usb(vdm_led=False, sleep=False, dock_again=False, usb_switches=False)[0], "usb"
        )
        self.assertEqual(len(res_min.changes), 5)
        self.assertGreater(len(res_min.left_out), 240)
        self.assertFalse(res_min.left_out.endswith("..."))

        for opt, reason in (
            ({"identity": False}, "identity check"),
            ({"status": False}, "status builder"),
            ({"pins_overlap_status": True}, "epilogue the pin patch returns through"),
        ):
            with self.subTest(opt=opt), self.assertRaisesRegex(resolver.ResolveError, reason):
                resolver.resolve_text(synthetic_usb(**opt)[0], "usb")

    def test_emitted_aarch64_disassembly_and_branch_targets(self):
        builders = {"usb": synthetic_usb, "eth": synthetic_eth, "nvservices": synthetic_nv, "omm": synthetic_omm}
        resolved = {target: resolver.resolve_detailed(build()[0], target) for target, build in builders.items()}
        for res in resolved.values():
            _verify_branches(self, res)
        try:
            import capstone
        except ImportError:
            self.skipTest("capstone not installed")
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        md.detail = True
        for target, res in resolved.items():
            for c in res.changes:
                code = c.after[:-24] if c.name == "usb_switches_switch2_dock" else c.after
                insns = list(md.disasm(code, c.offset))
                self.assertEqual(len(insns) * 4, len(code), f"{target}:{c.name} contains invalid AArch64 encoding")
                if c.name == "usb_switches_switch2_dock":
                    self.assertEqual((insns[2].mnemonic, insns[2].operands[1].imm), ("adr", c.offset + 25 * 4))
                    self.assertEqual((insns[4].mnemonic, insns[4].operands[1].imm), ("adr", c.offset + 28 * 4))
                    self.assertEqual(words(c.after[25 * 4 :]), [0x057E0001, 0x41, 1, 0x057E0001, 0x44, 1])

    def test_horizon_result_range_compressions(self):
        changes = {c.name: words(c.after) for c in resolver.resolve_text(synthetic_usb()[0], "usb")}
        # Verify emitted opcodes in vdm_query_switch2_dock[11..14] and wake_reenter_dp_call[2..6].
        unplug = changes["vdm_query_switch2_dock"][11:15]
        wake = changes["wake_reenter_dp_call"][2:7]
        r_u, r_w = unplug[0] & 31, wake[0] & 31
        self.assertEqual(unplug, [
            0x12005400 | r_u,
            0x51400000 | (0x40 << 10) | (r_u << 5) | r_u,
            0x51000000 | (0x686 << 10) | (r_u << 5) | r_u,
            0x7215741F | (r_u << 5),
        ])
        self.assertEqual(wake, [
            0x12005400 | r_w,
            0x51400000 | (0x4B << 10) | (r_w << 5) | r_w,
            0x51000000 | (0x86 << 10) | (r_w << 5) | r_w,
            0x13802400 | (r_w << 16) | (r_w << 5) | r_w,
            0x7100001F | (50 << 10) | (r_w << 5),
        ])
        for mod in (0, 1, 0x85, 0x86, 0x87, 0x1FF):
            for desc in (*range(20), *range(510, 525), *range(595, 655), 8190, 8191):
                for hi in (0, 0xA5C00000):
                    w0 = hi | (desc << 9) | mod
                    t_u = ((w0 & 0x3FFFFF) - 0x40000 - 0x686) & 0xFFFFFFFF
                    self.assertEqual((t_u & 0xFFFFF9FF) == 0, mod == 0x86 and 0x203 <= desc < 0x207)
                    t_w = ((w0 & 0x3FFFFF) - 0x4B000 - 0x86) & 0xFFFFFFFF
                    rot = ((t_w >> 9) | (t_w << 23)) & 0xFFFFFFFF
                    self.assertEqual(rot < 50, mod == 0x86 and 600 <= desc < 650)

    def test_synthetic_damaged_code_safety(self):
        rng = random.Random(2062)
        builders = {"usb": synthetic_usb, "eth": synthetic_eth, "nvservices": synthetic_nv, "omm": synthetic_omm}
        for target, build in builders.items():
            _check_damaged_code(self, rng, target, resolver.mapped(build()[0]), runs=120, span=16)

    def test_defines_validation(self):
        valid = (
            "#define S2DOCK_VID_NINTENDO 0x057Eu\n"
            "#define S2DOCK_CHANGES 18u\n"
            "#define S2DOCK_ETH_CHANGES 2\n"
            "#define S2DOCK_NV_CHANGES 2\n"
            "#define S2DOCK_OMM_CHANGES 2\n"
            "#define S2DOCK_MAX_WORDS 48u\n"
        )
        parsed = resolver._defines(valid)
        self.assertEqual((parsed["S2DOCK_VID_NINTENDO"], parsed["S2DOCK_CHANGES"]), (0x057E, 18))
        for bad in ("", "#define S2DOCK_CHANGES 0\n"):
            with self.assertRaises(resolver.ResolveError):
                resolver._defines(bad)
        for bad_bytes in (b"\x00", b"\x00\x00\x00"):
            with self.assertRaisesRegex(resolver.ResolveError, "multiple of 4"):
                resolver.resolve_text(bad_bytes, "nvservices")


def _branch_dest(pc: int, insn: int) -> int | None:
    if (insn & 0x7C000000) == 0x14000000:
        off, bits = insn & 0x03FFFFFF, 26
    elif (insn & 0xFF000010) == 0x54000000 or (insn & 0x7E000000) == 0x34000000:
        off, bits = (insn >> 5) & 0x7FFFF, 19
    elif (insn & 0x7E000000) == 0x36000000:
        off, bits = (insn >> 5) & 0x3FFF, 14
    else:
        return None
    return pc + ((off - (1 << bits)) if off & (1 << (bits - 1)) else off) * 4


def _verify_branches(case: unittest.TestCase, res: resolver.ResolveResult) -> None:
    patched = res.patched
    for c in res.changes:
        code = c.after[:-24] if c.name == "usb_switches_switch2_dock" else c.after
        for i, w in enumerate(words(code)):
            dest = _branch_dest(c.offset + i * 4, w)
            if dest is not None:
                case.assertTrue(0 <= dest < len(patched) and dest % 4 == 0, (c.name, hex(dest)))
                case.assertNotEqual(patched[dest : dest + 4], b"\x00\x00\x00\x00", (c.name, hex(dest)))


def _check_damaged_code(case: unittest.TestCase, rng: random.Random, target: str, text: bytes, runs: int, span: int) -> dict[str, int]:
    substitutes = [0x00000000, 0xD503201F, 0xD65F03C0, 0x52800000, 0x2A1F03E0, 0x14000002, 0x54000041, 0x94000004]
    sites = resolver.resolve_text(text, target)
    outcomes = {"same": 0, "fewer": 0, "refused": 0}
    for _ in range(runs):
        site = rng.choice(sites)
        at = max(0, min(site.offset + 4 * rng.randrange(-span, len(site.after) // 4 + span), len(text) - 4))
        (word,) = struct.unpack_from("<I", text, at)
        word = rng.choice(substitutes) if rng.random() < 0.5 else word ^ (1 << rng.randrange(32))
        damaged = text[:at] + struct.pack("<I", word) + text[at + 4 :]
        try:
            res = resolver.resolve_detailed(damaged, target)
        except resolver.ResolveError:
            outcomes["refused"] += 1
            continue
        _verify_branches(case, res)
        found = [(c.name, c.offset) for c in res.changes]
        expected = [(c.name, c.offset) for c in sites]
        outcomes["same" if found == expected else "fewer"] += 1
        if found != expected:
            case.assertEqual(found, [s for s in expected if s in found])
            case.assertTrue(all(name.startswith(OPTIONAL) for name, _ in set(expected) - set(found)))
            case.assertIsNotNone(res.left_out)
    return outcomes


@unittest.skipUnless(DUMPS.is_dir(), "no fw 22.1.0 modules under $S2DOCK_DUMPS")
class Firmware22Test(unittest.TestCase):
    """SHA-256 verification and mutation checks against real fw 22.1.0 modules."""

    def test_each_module_gives_its_records_and_every_other_one_is_refused(self):
        for path in sorted(DUMPS.glob("*/main")):
            nso, own = Nso.load(path), TITLES.get(path.parent.name)
            for target in resolver.TARGETS:
                with self.subTest(module=path.parent.name, target=target):
                    if target == own:
                        changes = resolver.resolve_nso(nso, target).changes
                        self.assertEqual(digest(changes), EXPECTED[target], [(c.name, hex(c.offset)) for c in changes])
                        self.assertEqual(resolver.resolve_nso(nso).target, target)
                    else:
                        with self.assertRaises(resolver.ResolveError):
                            resolver.resolve_nso(nso, target)

    def test_omm_boot_sleep_flag(self):
        omm = Nso.load(DUMPS / "0100000000000045" / "main").segments["text"].data
        res = resolver.resolve_detailed(omm, "omm")
        self.assertEqual(res.omm_bytes, (0x143B4B, 0x143B4A))  # object 0x142940 + 0x120b, + 0x120a
        self.assertEqual(
            [(c.name, c.offset) for c in res.changes],
            [("omm_no_sleep_after_charger_power_on", 0x5A608), ("omm_tv_on_after_charger_power_on", 0x5A560)],
        )
        for c in res.changes:
            (before,), (after,) = struct.unpack("<I", c.before), struct.unpack("<I", c.after)
            self.assertEqual((before & 0xFFC0001F, after, before & 31), (0x39000008, before | 31, 8))
        for title in (t for t, name in TITLES.items() if name != "omm"):
            text = Nso.load(DUMPS / title / "main").segments["text"].data
            with self.assertRaises(resolver.ResolveError):
                resolver.resolve_detailed(text, "omm")

    def test_the_padding_changes_are_left_out_alone(self):
        text = resolver.mapped(Nso.load(DUMPS / "0100000000000006" / "main").segments["text"].data)
        full = {c.name: c for c in resolver.resolve_text(text, "usb")}
        for cave, prefix in (("dock_again_as_host_check", "dock_again_"), ("usb_switches_switch2_dock", "usb_switches_")):
            at = full[cave].offset
            filled = text[:at] + struct.pack("<I", 0xD503201F) + text[at + 4 :]
            sub = resolver.resolve_detailed(filled, "usb")
            self.assertEqual(set(full) - {c.name for c in sub.changes}, {name for name in full if name.startswith(prefix)})
            self.assertIn("no room", sub.left_out)

    def test_damaged_code_gives_the_same_sites_or_is_refused(self):
        rng = random.Random(2062)
        for title, target in TITLES.items():
            text = resolver.mapped(Nso.load(DUMPS / title / "main").segments["text"].data)
            outcomes = _check_damaged_code(self, rng, target, text, runs=200, span=24)
            least = 2 if target == "omm" else 5
            self.assertGreater(outcomes["same"], 10, (target, outcomes))
            self.assertGreater(outcomes["fewer"] + outcomes["refused"], 2 * least, (target, outcomes))
            self.assertGreater(outcomes["refused"], least, (target, outcomes))


if __name__ == "__main__":
    unittest.main()
