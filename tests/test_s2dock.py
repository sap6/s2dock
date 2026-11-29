# SPDX-License-Identifier: GPL-2.0-or-later
import contextlib
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from s2dock import __version__, cli, resolver
from s2dock.cli import main
from s2dock.nso import HEADER_SIZE, LZ4Error, Nso, NsoError, decompress_lz4

from asm import NOP, synthetic_eth, synthetic_nv, synthetic_omm, synthetic_usb

LZ4_PLAIN = (
    b"s2dock " * 9 + bytes(40) + bytes(range(32)) + b"abcabcabcabcabcabcabc" + b"\xff" * 300 + b"tail"
)
LZ4_PACKED = bytes.fromhex(
    "7f7332646f636b200700251f00010015fe130102030405060708090a0b0c0d0e0f1011121314"
    "15161718191a1b1c1d1e1f61626303001fff0100ff1850ff7461696c"
)
BUILD_ID = bytes(range(1, 21)).hex().upper()


def lz4_literals(data: bytes) -> bytes:
    out = bytearray([min(len(data), 15) << 4])
    if len(data) >= 15:
        rest = len(data) - 15
        while rest >= 255:
            out.append(255)
            rest -= 255
        out.append(rest)
    return bytes(out + data)


def build_nso(text: bytes, rodata: bytes = b"", data: bytes = b"", compress=True, module_id=None, check_hashes=True) -> bytes:
    header = bytearray(HEADER_SIZE)
    header[0:4] = b"NSO0"
    header[0x40:0x60] = module_id if module_id is not None else bytes.fromhex(BUILD_ID) + bytes(12)
    flags, file_off, mem_off, blobs = 0, HEADER_SIZE, 0, []
    for i, seg in enumerate((text, rodata, data)):
        stored = lz4_literals(seg) if compress else seg
        flags |= ((1 << (3 + i)) if check_hashes else 0) | ((1 << i) if compress else 0)
        struct.pack_into("<3I", header, 0x10 + 0x10 * i, file_off, mem_off, len(seg))
        struct.pack_into("<I", header, 0x60 + 4 * i, len(stored))
        header[0xA0 + 0x20 * i : 0xC0 + 0x20 * i] = hashlib.sha256(seg).digest()
        blobs.append(stored)
        file_off += len(stored)
        mem_off = (mem_off + len(seg) + 0xFFF) & ~0xFFF
    struct.pack_into("<I", header, 0x0C, flags)
    return bytes(header) + b"".join(blobs)


def _run_cli(*argv: str) -> tuple[int, str, str]:
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = main(list(argv))
    return rc, out.getvalue(), err.getvalue()


class Lz4Test(unittest.TestCase):
    def test_reference_vector_and_literals(self):
        self.assertEqual(decompress_lz4(LZ4_PACKED, len(LZ4_PLAIN)), LZ4_PLAIN)
        for size in (0, 1, 14, 15, 16, 269, 270, 271, 5000):
            data = bytes(i % 251 for i in range(size))
            self.assertEqual(decompress_lz4(lz4_literals(data), size), data)

    def test_rejects_bad_input(self):
        # Includes negative size and match-expansion bomb (declares 8 B, expands to 1 MiB).
        bomb = bytes([0x1F, 0x41, 0x01, 0x00]) + b"\xff" * 4096 + b"\x00"
        for blob, size in (
            (LZ4_PACKED[:-3], len(LZ4_PLAIN)),
            (LZ4_PACKED, len(LZ4_PLAIN) + 1),
            (bytes.fromhex("10410500"), 9),
            (b"", -1),
            (bomb, 8),
        ):
            with self.assertRaises(LZ4Error):
                decompress_lz4(blob, size)

    def test_matches_reference_library(self):
        try:
            import lz4.block
        except ImportError:
            self.skipTest("lz4 not installed")
        import random

        rng = random.Random(1)
        for _ in range(200):
            size = rng.randrange(0, 4000)
            alphabet = rng.choice((2, 4, 16, 256))
            data = bytes(rng.randrange(alphabet) for _ in range(size))
            self.assertEqual(decompress_lz4(lz4.block.compress(data, store_size=False), size), data)


class NsoTest(unittest.TestCase):
    def test_parse_and_corruption(self):
        text, ro, data = struct.pack("<I", NOP) * 16, b"cradle\0" * 10, bytes(48)
        for compress in (True, False):
            nso = Nso.parse(build_nso(text, ro, data, compress=compress))
            self.assertEqual(
                (nso.build_id, nso.segments["text"].data, nso.segments["rodata"].mem_offset),
                (BUILD_ID, text, 0x1000),
            )
            self.assertTrue(all(s.hash_ok for s in nso.segments.values()))
        self.assertEqual(Nso.parse(build_nso(text, module_id=bytes(0x20))).build_id, "00")
        raw = bytearray(build_nso(text, compress=False))
        raw[HEADER_SIZE + 8] ^= 0xFF
        oob_empty = bytearray(build_nso(text, b"", b"", compress=False))
        struct.pack_into("<I", oob_empty, 0x20, len(oob_empty) + 0x100)
        in_hdr = bytearray(build_nso(text, b"", b"", compress=False))
        struct.pack_into("<I", in_hdr, 0x20, 0x40)
        for bad in (bytes(raw), b"ELF\0" + bytes(0x200), bytes(oob_empty), bytes(in_hdr)):
            with self.assertRaises(NsoError):
                Nso.parse(bad)


class CliAndPackageTest(unittest.TestCase):
    def setUp(self):
        if not resolver.find_compiler():
            self.skipTest("no C compiler")
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.text, _ = synthetic_nv()
        (self.dir / "main").write_bytes(build_nso(self.text, b"ro", b"data"))

    def test_commands_and_refusal(self):
        rc1, out1, _ = _run_cli("check", str(self.dir / "main"), "--disasm", "1")
        rc2, out2, _ = _run_cli("info", str(self.dir / "main"))
        self.assertEqual((rc1, rc2), (0, 0))
        self.assertIn("sha256 ok", out2)
        for change in resolver.resolve_text(self.text, "nvservices"):
            self.assertIn(f"{change.offset:08x}  {change.before.hex(' ')} -> {change.after.hex(' ')}", out1)

        unchecked = bytearray(build_nso(self.text, compress=False, check_hashes=False))
        unchecked[HEADER_SIZE] ^= 1
        (self.dir / "mismatch").write_bytes(unchecked)
        rc_m, out_m, _ = _run_cli("info", str(self.dir / "mismatch"))
        self.assertEqual(rc_m, 0)
        self.assertIn("sha256 MISMATCH", out_m)

        for mod_name, mod_bytes, snippet in (
            ("omm", synthetic_omm()[0], "sleep byte at module offset 0x145c5"),
            ("omm", synthetic_omm(clobber_x0=True)[0], "no byte: the setup's object register not found"),
            ("eth", synthetic_eth()[0], "eth_query_retry_switch2_dock"),
            ("usb", synthetic_usb(hub_shrink_wrap=True)[0], "left out: USB switches"),
        ):
            path = self.dir / f"{mod_name}.nso"
            path.write_bytes(build_nso(mod_bytes))
            rc, out, _ = _run_cli("check", str(path), "--disasm", "1")
            self.assertEqual(rc, 0)
            self.assertIn(snippet, out)

        (self.dir / "broken").write_bytes(build_nso(synthetic_nv(equalisation=False)[0], b"ro", b"data"))
        for args in (["--module", "nvservices"], []):
            rc, _, err = _run_cli("check", str(self.dir / "broken"), *args)
            self.assertEqual(rc, 1)
            self.assertIn("DisplayPort training waits", err)

        # Multiple NSO arguments report every file and return non-zero if any fails.
        rc_multi, out_multi, err_multi = _run_cli("info", str(self.dir / "main"), str(self.dir / "eth.nso"))
        self.assertEqual((rc_multi, err_multi), (0, ""))
        self.assertEqual(out_multi.count("==> "), 2)
        rc_mix, out_mix, err_mix = _run_cli("check", str(self.dir / "main"), str(self.dir / "broken"), str(self.dir / "eth.nso"))
        self.assertEqual(rc_mix, 1)
        self.assertIn("(nvservices): all sites found", out_mix)
        self.assertIn("(eth): all sites found", out_mix)
        self.assertIn("broken: ", err_mix)

        shifted = bytearray(build_nso(self.text, compress=False))
        struct.pack_into("<I", shifted, 0x14, 0x1000)
        with self.assertRaisesRegex(resolver.ResolveError, "does not start at module offset 0"):
            resolver.resolve_nso(Nso.parse(bytes(shifted)))
        with self.assertRaisesRegex(resolver.ResolveError, "unknown target module"):
            resolver.resolve_text(self.text, "unknown")

        with mock.patch.dict(sys.modules, {"capstone": None}):
            rc, no_cap, _ = _run_cli("check", str(self.dir / "main"), "--disasm", "0")
            self.assertEqual(rc, 0)
            self.assertEqual(no_cap.count("(install capstone for disassembly)"), 1)
        if cli._disassembler() is not None:
            rc, zero_out, _ = _run_cli("check", str(self.dir / "main"), "--disasm", "0")
            self.assertEqual(rc, 0)
            self.assertIn("before:", zero_out)
            self.assertFalse(any(line.startswith("    ") for line in zero_out.splitlines()))

        ver_out = io.StringIO()
        with contextlib.redirect_stdout(ver_out), self.assertRaises(SystemExit) as ver_exit:
            main(["--version"])
        self.assertEqual((ver_exit.exception.code, ver_out.getvalue().strip()), (0, __version__))
        for bad_disasm in ("-1", "abc"):
            err_buf = io.StringIO()
            with contextlib.redirect_stderr(err_buf), self.assertRaises(SystemExit) as bad_arg:
                main(["check", str(self.dir / "main"), "--disasm", bad_disasm])
            self.assertEqual(bad_arg.exception.code, 2)
            self.assertIn("non-negative integer", err_buf.getvalue())

    def test_standalone_package_outside_checkout(self):
        repo = Path(__file__).resolve().parent.parent
        pkg_root = self.dir / "isolated_site"
        shutil.copytree(repo / "s2dock", pkg_root / "s2dock")
        shutil.copytree(repo / "runtime" / "resolver", pkg_root / "s2dock" / "_runtime")
        env = {**os.environ, "PYTHONPATH": str(pkg_root), "XDG_CACHE_HOME": str(self.dir / "cache")}
        run = subprocess.run(
            [sys.executable, "-m", "s2dock", "check", str(self.dir / "main")],
            check=False, cwd=self.dir, env=env, capture_output=True, text=True,
        )
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("(nvservices): all sites found", run.stdout)


class SysmoduleArtifactTest(unittest.TestCase):
    def test_built_exefs_nsp_matches_npdm(self):
        sysmod = Path(__file__).resolve().parent.parent / "runtime/sysmodule"
        contents = sysmod / "out/atmosphere/contents/4200005332444F43"
        nsp_path = contents / "exefs.nsp"
        if not nsp_path.exists():
            self.skipTest("sysmodule not built")
        self.assertTrue((contents / "flags/boot2.flag").is_file())
        toolbox = json.loads((contents / "toolbox.json").read_text())
        self.assertEqual((toolbox["tid"], toolbox["requires_reboot"]), ("4200005332444F43", True))
        pfs = nsp_path.read_bytes()
        self.assertEqual(pfs[:4], b"PFS0")
        count, str_size = struct.unpack_from("<II", pfs, 4)
        str_base, data_base = 0x10 + count * 0x18, 0x10 + count * 0x18 + str_size
        files = {}
        for i in range(count):
            off, size, name_off = struct.unpack_from("<QQI", pfs, 0x10 + i * 0x18)
            name = pfs[str_base + name_off :].split(b"\0", 1)[0].decode()
            files[name] = pfs[data_base + off : data_base + off + size]
        self.assertEqual(sorted(files), ["main", "main.npdm"])
        nso = Nso.parse(files["main"])
        svcs = {(w >> 5) & 0xFFFF for (w,) in struct.iter_unpack("<I", nso.segments["text"].data)
                if (w & 0xFFE0001F) == 0xD4000001}
        cfg = json.loads((sysmod / "s2dock.json").read_text())
        allowed = {int(v, 16) for c in cfg["kernel_capabilities"] if c["type"] == "syscalls"
                   for v in c["value"].values()}
        self.assertFalse(svcs - allowed, svcs - allowed)
        npdm = files["main.npdm"]
        aci0 = struct.unpack_from("<I", npdm, 0x70)[0]
        self.assertEqual(npdm[:4], b"META")
        self.assertEqual(struct.unpack_from("<Q", npdm, aci0 + 0x10)[0], 0x4200005332444F43)


if __name__ == "__main__":
    unittest.main()
