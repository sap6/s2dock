# SPDX-License-Identifier: GPL-2.0-or-later
"""Host tests for runtime/sysmodule/main.c compiled against tests/fake_switch."""

import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from s2dock import resolver
from s2dock.nso import Nso
from s2dock.resolver import apply_changes as patched

from asm import synthetic_eth, synthetic_nv, synthetic_omm, synthetic_usb
from test_resolver import DUMPS, TITLES

REPO = Path(__file__).resolve().parent.parent
BUILD_ID = bytes(range(0x41, 0x55)).hex().upper()  # the fake's nvservices
PC, LR, STACK, GPR, FP = 1, 2, 3, 4, 5  # where a thread holds an address (FAKE_BUSY_IN)
ABSENT = "not patched: process or its module list not found"
ENV = {
    "usb": ("FAKE_TEXT", "FAKE_MEMORY"),
    "eth": ("FAKE_ETH_TEXT", "FAKE_ETH_MEMORY"),
    "nvservices": ("FAKE_NV_TEXT", "FAKE_NV_MEMORY"),
    "omm": ("FAKE_OMM_TEXT", "FAKE_OMM_MEMORY"),
}


def _sanitize_flags(compiler: str) -> list[str]:
    if not os.environ.get("S2DOCK_SANITIZE"):
        return []
    full = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    probe = subprocess.run(
        [compiler, *full, "-x", "c", "-", "-o", os.devnull],
        check=False, input="int main(void) { return 0; }\n", text=True, capture_output=True,
    )
    return full if probe.returncode == 0 else ["-fsanitize=undefined", "-fsanitize-trap=undefined"]


class SysmoduleLogicTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = resolver.find_compiler()
        if not compiler:
            raise unittest.SkipTest("no C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.program = Path(cls.tmp.name) / "s2dock-sysmodule"
        sources = ["runtime/sysmodule/main.c", "runtime/resolver/resolve.c", "tests/fake_switch/fake.c"]
        subprocess.run(
            [compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", *_sanitize_flags(compiler),
             "-Itests/fake_switch", "-Iruntime/resolver", "-o", str(cls.program), *sources],
            check=True, cwd=REPO,
        )

    def setUp(self):
        self.card = tempfile.TemporaryDirectory()
        self.addCleanup(self.card.cleanup)
        self.dir = Path(self.card.name)
        (self.dir / "sdmc:").mkdir()
        self.flags = self.dir / "sdmc:" / "config" / "s2dock"
        self.text, _ = synthetic_nv()
        self.padded = resolver.mapped(self.text)
        self.changes = resolver.resolve_text(self.text, "nvservices")
        self.done = patched(self.text, self.changes)

    def run_module(self, texts: dict, **settings) -> dict:
        env = {**os.environ, **{k: str(v) for k, v in settings.items()}}
        for name, text in texts.items():
            (self.dir / name).write_bytes(text)
            (self.dir / f"{name}.out").unlink(missing_ok=True)
            env[ENV[name][0]], env[ENV[name][1]] = name, f"{name}.out"
        run = subprocess.run([str(self.program)], check=False, cwd=self.dir, env=env, capture_output=True, text=True)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", ""))
        return {
            name: (self.dir / f"{name}.out").read_bytes() if (self.dir / f"{name}.out").exists() else None
            for name in texts
        }

    def boot(self, text=None, **settings) -> bytes | None:
        texts = {"nvservices": self.text if text is None else text}
        return self.run_module(texts, FAKE_TARGET="nvservices", **settings)["nvservices"]

    def log(self, module="nvservices") -> list[str]:
        path = self.flags / "log.txt"
        return [line for line in path.read_text().splitlines() if f" {module} " in line] if path.exists() else []

    def run_logged(self, texts: dict, module="omm", **settings) -> tuple[dict, list[str]]:
        (self.flags / "log.txt").unlink(missing_ok=True)
        return self.run_module(texts, **settings), [line.split(": ", 1)[1] for line in self.log(module)]

    def test_patches_the_running_module_at_every_boot(self):
        self.assertEqual(self.boot(), self.done)
        self.assertEqual(self.boot(), self.done)
        self.assertEqual(self.log(), [f"fw 23.0.1 nvservices {BUILD_ID}: patched"] * 2)
        self.assertEqual(
            (self.log("usb"), self.log("eth")),
            ([f"fw 23.0.1 usb ?: {ABSENT}"] * 2, [f"fw 23.0.1 eth ?: {ABSENT}"] * 2),
        )
        self.assertEqual(sorted(p.name for p in self.flags.iterdir()), ["log.txt"])

    def test_flag_files_leave_modules_out(self):
        self.flags.mkdir(parents=True)
        for flag in ("no-eth", "no-display"):
            (self.flags / flag).touch()
        self.assertIsNone(self.boot())
        self.assertEqual((self.flags / "log.txt").read_text().splitlines(), [f"fw 23.0.1 usb ?: {ABSENT}"])
        # A subdirectory with a flag name is ignored (FsDirOpenMode_ReadFiles).
        (self.flags / "no-display").unlink()
        (self.flags / "no-display").mkdir()
        self.assertEqual(self.boot(), self.done)
        # More than one fsDirRead batch (>16 entries) still finds flag files.
        (self.flags / "no-display").rmdir()
        for i in range(20):
            (self.flags / f"extra-{i:02d}").touch()
        (self.flags / "no-display").touch()
        self.assertIsNone(self.boot())

    def test_waits_while_a_thread_is_in_the_middle_of_a_change(self):
        for where in (PC, LR, STACK, GPR, FP):
            with self.subTest(where=where):
                busy = {"FAKE_BUSY_AT": self.changes[0].offset + 4, "FAKE_BUSY_IN": where}
                self.assertEqual(self.boot(**busy, FAKE_BUSY_FOR=3), self.done)
                self.assertEqual(self.boot(**busy), self.padded)
                self.assertTrue(self.log()[-1].endswith("not patched: a thread was running the code to patch"))
        self.assertEqual(self.boot(FAKE_IPC_STACK=2), self.done)
        self.assertEqual(self.boot(FAKE_IPC_STACK=1000), self.padded)
        # If code mutates between locate() and a busy retry, pre-write verification aborts cleanly.
        mut_off = self.changes[0].offset
        mut_expected = bytearray(self.padded)
        mut_expected[mut_off] ^= 0xFF
        self.assertEqual(self.boot(FAKE_IPC_STACK=1, FAKE_MUTATE_AT=mut_off), bytes(mut_expected))
        self.assertTrue(self.log()[-1].endswith("not patched: the code changed after it was located"))

    def test_a_thread_at_the_edge_of_a_change_does_not_wait(self):
        for offset in (self.changes[0].offset, self.changes[0].offset + len(self.changes[0].after)):
            with self.subTest(offset=offset):
                self.assertEqual(self.boot(FAKE_BUSY_AT=offset, FAKE_BUSY_IN=PC), self.done)

    def test_errors_that_retry_and_errors_that_do_not(self):
        self.assertEqual(self.boot(FAKE_ATTACH_BUSY=5), self.done)
        self.assertIsNone(self.boot(FAKE_ATTACH_BUSY=1000))
        self.assertEqual(self.log()[-1], "fw 23.0.1 nvservices ?: not patched: cannot attach to the process")
        self.assertEqual(self.boot(FAKE_FAIL_THREADS=1), self.padded)
        self.assertTrue(self.log()[-1].endswith("not patched: cannot list the threads"))

    def test_a_service_that_does_not_start_is_reported(self):
        self.assertIsNone(self.boot(FAKE_FAIL_LDR=1))
        self.assertIsNone(self.boot(FAKE_FAIL_SETSYS=1))
        self.assertEqual(
            self.log("usb"),
            ["fw 23.0.1 usb ?: not patched: ldr:dmnt would not start",
             "fw 0.0.0 usb ?: not patched: the firmware version could not be read"],
        )

    def test_unknown_code_is_left_untouched(self):
        broken, _ = synthetic_nv(clock_recovery_copies=2)
        self.assertEqual(self.boot(broken), resolver.mapped(broken))
        self.assertEqual(
            self.log(),
            [(f"fw 23.0.1 nvservices {BUILD_ID}: not patched: DisplayPort training waits "
              "(interval byte x 4 ms) not found exactly once each")],
        )
        for bad_size, expected_err in ((0, "no code at the module base"), (6, "no code at the module base"),
                                       (0x200000, "text segment larger than the buffer")):
            self.assertEqual(self.boot(FAKE_TEXT_REGION_SIZE=bad_size), self.padded)
            self.assertTrue(self.log()[-1].endswith(f"not patched: {expected_err}"))
        self.assertEqual(self.boot(FAKE_EXTRA_MODULE=1), self.done)

    def test_a_failed_or_wrong_write_is_undone(self):
        for number in range(1, len(self.changes) + 1):
            for kind in ("FAKE_FAIL_WRITE", "FAKE_CORRUPT_WRITE"):
                with self.subTest(kind=kind, number=number):
                    self.assertEqual(self.boot(**{kind: number}), self.padded)
                    self.assertTrue(self.log()[-1].endswith("not patched: writing the module failed; changes undone"))

    def _check_modules_suite(self, texts: dict[str, bytes]):
        changes = {name: resolver.resolve_text(raw, name) for name, raw in texts.items()}
        expected = {name: patched(texts[name], changes[name]) for name in texts}

        # Normal boot outside dock: usb, eth, nvservices patched; omm untouched; usb attached only once.
        out, _ = self.run_logged(texts, "usb", FAKE_MAX_ATTACHES=1, FAKE_EXTRA_MODULE=1)
        self.assertEqual(out, {name: expected[name] if name != "omm" else None for name in texts})
        self.assertEqual([line.split(": ", 1)[1] for line in (self.flags / "log.txt").read_text().splitlines()], ["patched"] * 3)

        # `no-usb-switches` skips only usb_switches_* and never leaks across eth/nvservices.
        (self.flags / "no-usb-switches").touch()
        without = [c for c in changes["usb"] if not c.name.startswith("usb_switches_")]
        self.assertEqual(len(without), len(changes["usb"]) - 2)
        out, lines = self.run_logged(texts, "usb")
        self.assertEqual((out["usb"], out["eth"], out["nvservices"]), (patched(texts["usb"], without), expected["eth"], expected["nvservices"]))
        self.assertEqual(lines, ["patched, without the USB switches"])

        at = next(c.offset for c in changes["usb"] if c.name == "dock_again_as_host_check")
        damaged = texts["usb"][:at] + struct.pack("<I", 0xD503201F) + texts["usb"][at + 4 :]
        _, lines = self.run_logged({"usb": damaged}, "usb")
        self.assertEqual(lines, ["patched, without the USB switches; left out: " + resolver.resolve_detailed(damaged, "usb").left_out])
        (self.flags / "no-usb-switches").unlink()

        changed = bytearray(texts["usb"])
        wake = next(c for c in changes["usb"] if c.name == "wake_after_plug_switch2_dock")
        changed[wake.offset - 4 : wake.offset] = b"\x1f\x20\x03\xd5"
        sub = resolver.resolve_detailed(bytes(changed), "usb")
        self.assertEqual([c.name for c in sub.changes], [c.name for c in changes["usb"] if c is not wake])
        out, lines = self.run_logged({"usb": bytes(changed)}, "usb")
        self.assertEqual(out["usb"], sub.patched)
        self.assertEqual(lines, ["patched; left out: full wake: plug-alert branch not found exactly once"])

    def _check_boot_in_dock_suite(self, usb: bytes, omm: bytes, omm_no_tv: bytes, not_omm: bytes):
        refused = {"FAKE_DOCK_PID": 0x2062, "FAKE_DOCK_HANDLED": 1}
        soft_reset, hard_reset = "05 2c 2c", "05 08 08"
        start = "started in the Switch 2 dock: "
        here = "patched for a start in the Switch 2 dock"

        def usb_boot(**settings):
            (self.dir / "i2c").unlink(missing_ok=True)
            _, lines = self.run_logged({"usb": usb}, "usb", FAKE_I2C_LOG="i2c", **settings)
            sent = (self.dir / "i2c").read_text().splitlines() if (self.dir / "i2c").exists() else []
            self.assertEqual(lines[0], "patched")
            return sent, lines[1:]

        self.assertEqual(usb_boot(**refused, FAKE_DOCK_ANSWERS=0x2C, FAKE_EXTRA_MODULE=1), ([soft_reset], [start + "docked after a USB-PD soft reset"]))
        self.assertEqual(usb_boot(**refused, FAKE_DOCK_ANSWERS=8), ([soft_reset, hard_reset], [start + "docked after a USB-PD hard reset"]))
        self.assertEqual(usb_boot(**refused), ([soft_reset, hard_reset], [start + "docking did not start; take the console out and dock it again"]))
        self.assertEqual(usb_boot(**refused, FAKE_FAIL_I2C=1), ([soft_reset], [start + "the USB-PD controller could not be reached"]))
        self.assertEqual(usb_boot(), ([], []))
        self.assertEqual(usb_boot(FAKE_DOCK_PID=0x2003, FAKE_DOCK_HANDLED=1), ([], []))
        self.assertEqual(usb_boot(FAKE_DOCK_PID=0x2062), ([], [start + "docking was still under way; nothing sent"]))
        self.assertEqual(usb_boot(**refused, FAKE_DOCK_UP=1), ([], []))

        omm_res = resolver.resolve_detailed(omm, "omm")
        sleep_off = omm_res.changes[0].offset
        stores = omm_res.patched
        flag_at, tv_at = omm_res.omm_bytes

        def omm_boot(flag, tv, answers=0x2C, **settings):
            out, lines = self.run_logged(
                {"usb": usb, "omm": omm}, FAKE_I2C_LOG="i2c", FAKE_DOCK_ANSWERS=answers,
                FAKE_OMM_FLAG_AT=flag_at, FAKE_OMM_FLAG=flag, FAKE_OMM_TV_AT=tv_at, FAKE_OMM_TV=tv, **settings
            )
            modules = [line.split(" ")[2] for line in (self.flags / "log.txt").read_text().splitlines()]
            self.assertEqual(modules[:2], ["omm", "usb"])
            return out["omm"], lines

        for flag, tv, line in (
            (0, 0, here),
            (1, 0, here + "; the sleep byte was already set and is cleared"),
            (2, 0, here + "; the sleep byte was left alone"),
            (0, 1, here + "; the TV switch-on byte was already set and is cleared"),
            (1, 2, here + "; the sleep byte was already set and is cleared; the TV switch-on byte was left alone"),
        ):
            with self.subTest(flag=flag, tv=tv):
                memory, lines = omm_boot(flag, tv, **refused)
                self.assertEqual(memory[: len(stores)], stores)
                self.assertEqual((memory[flag_at], memory[tv_at]), (0 if flag == 1 else flag, 0 if tv == 1 else tv))
                self.assertEqual(lines, [line])

        memory, _ = omm_boot(1, 1, FAKE_DOCK_PID=0x2062)
        self.assertEqual((memory[: len(stores)], memory[flag_at], memory[tv_at]), (stores, 0, 0))
        for busy in ({"FAKE_IPC_STACK": 1000}, {"FAKE_BUSY_AT": sleep_off, "FAKE_BUSY_IN": PC}):
            with self.subTest(busy=busy):
                memory, lines = omm_boot(1, 0, FAKE_TARGET="omm", **busy, **refused)
                self.assertEqual((memory[: len(stores)], memory[flag_at]), (stores, 0))
                self.assertEqual(lines, [here + "; the sleep byte was already set and is cleared"])

        # Docked boot when initial attaches to usb are busy: omm is still patched before usb.
        out, _ = self.run_logged(
            {"usb": usb, "omm": omm}, FAKE_I2C_LOG="i2c", FAKE_DOCK_ANSWERS=0x2C, FAKE_ATTACH_BUSY=30,
            FAKE_OMM_FLAG_AT=flag_at, FAKE_OMM_FLAG=1, **refused
        )
        self.assertEqual((out["omm"][: len(stores)], out["omm"][flag_at]), (stores, 0))
        self.assertEqual(
            [line.split(" ")[2] + ": " + line.split(": ", 1)[1] for line in (self.flags / "log.txt").read_text().splitlines()],
            ["omm: " + here + "; the sleep byte was already set and is cleared", "usb: patched",
             "eth: " + ABSENT, "nvservices: " + ABSENT, "usb: " + start + "docked after a USB-PD soft reset"],
        )

        out, lines = self.run_logged(
            {"usb": usb, "omm": omm}, FAKE_I2C_LOG="i2c", FAKE_ATTACH_BUSY=1000, FAKE_OMM_FLAG_AT=flag_at, FAKE_OMM_FLAG=1
        )
        self.assertEqual((out["omm"], lines), (None, []))

        no_tv_res = resolver.resolve_detailed(omm_no_tv, "omm")
        self.assertEqual([c.name for c in no_tv_res.changes], ["omm_no_sleep_after_charger_power_on"])
        out, lines = self.run_logged(
            {"usb": usb, "omm": omm_no_tv}, FAKE_I2C_LOG="i2c", FAKE_DOCK_ANSWERS=0x2C,
            FAKE_OMM_FLAG_AT=flag_at, FAKE_OMM_FLAG=1, **refused
        )
        self.assertEqual((out["omm"][: len(no_tv_res.patched)], out["omm"][flag_at]), (no_tv_res.patched, 0))
        self.assertEqual(
            lines,
            [here + "; the sleep byte was already set and is cleared; left out: the TV switch-on byte (omm then skips turning the TV on once)"],
        )

        out, lines = self.run_logged({"usb": usb, "omm": not_omm}, FAKE_I2C_LOG="i2c", FAKE_DOCK_ANSWERS=0x2C, **refused)
        self.assertEqual((out["omm"], lines), (resolver.mapped(not_omm), ["not patched: the sleep byte's request handler not found exactly once"]))

        memory, _ = omm_boot(1, 0, answers=0, **refused)
        self.assertEqual((memory[: len(stores)], memory[flag_at]), (stores, 0))
        out, lines = self.run_logged(
            {"usb": usb, "omm": omm}, FAKE_I2C_LOG="i2c", FAKE_OMM_FLAG_AT=flag_at, FAKE_OMM_FLAG=1, FAKE_DOCK_PID=0x2003, FAKE_DOCK_HANDLED=1
        )
        self.assertEqual((out["omm"], lines), (None, []))

        (self.flags / "no-boot-dock").touch()
        self.assertEqual(usb_boot(**refused, FAKE_DOCK_ANSWERS=8), ([], []))
        (self.flags / "no-boot-dock").unlink()

    def test_synthetic_all_modules_and_boot_in_dock(self):
        texts = {
            "usb": synthetic_usb()[0],
            "eth": synthetic_eth()[0],
            "nvservices": self.text,
            "omm": synthetic_omm()[0],
        }
        self._check_modules_suite(texts)

        # Longest usb log line (all 4 optional groups left out + `no-usb-switches`) written in full.
        usb_min, _ = synthetic_usb(vdm_led=False, sleep=False, dock_again=False, usb_switches=False)
        (self.flags / "no-usb-switches").touch()
        _, lines = self.run_logged({"usb": usb_min}, "usb")
        self.assertEqual(lines, ["patched, without the USB switches; left out: " + resolver.resolve_detailed(usb_min, "usb").left_out])
        (self.flags / "no-usb-switches").unlink()

        self._check_boot_in_dock_suite(texts["usb"], texts["omm"], synthetic_omm(tv_reader=False)[0], self.text)

        omm_unsure, _ = synthetic_omm(clobber_x0=True)
        out, lines = self.run_logged(
            {"usb": texts["usb"], "omm": omm_unsure},
            FAKE_I2C_LOG="i2c", FAKE_DOCK_PID=0x2062, FAKE_DOCK_HANDLED=1, FAKE_DOCK_ANSWERS=0x2C,
        )
        self.assertEqual(out["omm"], resolver.resolve_detailed(omm_unsure, "omm").patched)
        self.assertEqual(lines, ["patched for a start in the Switch 2 dock; the sleep byte was not found; the TV switch-on byte was not found"])

    @unittest.skipUnless(DUMPS.is_dir(), "no fw 22.1.0 modules under $S2DOCK_DUMPS")
    def test_firmware_22_1_0(self):
        texts = {name: Nso.load(DUMPS / title / "main").segments["text"].data for title, name in TITLES.items()}
        self._check_modules_suite(texts)
        no_tv = bytearray(texts["omm"])
        for reader in (0x5A740, 0x5AB9C):
            no_tv[reader : reader + 4] = b"\x1f\x20\x03\xd5"
        self._check_boot_in_dock_suite(texts["usb"], texts["omm"], bytes(no_tv), texts["nvservices"])


if __name__ == "__main__":
    unittest.main()
