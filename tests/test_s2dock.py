# SPDX-License-Identifier: GPL-2.0-or-later
import contextlib
import hashlib
import io
import struct
import tempfile
import unittest
from pathlib import Path

from s2dock import __version__
from s2dock.cli import main
from s2dock.nso import HEADER_SIZE, LZ4Error, Nso, NsoError, decompress_lz4

NOP = 0xD503201F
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


class CliInfoTest(unittest.TestCase):
    def test_info_and_version(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "main"
            path.write_bytes(build_nso(struct.pack("<I", NOP) * 16, b"ro", b"data"))
            rc, out, err = _run_cli("info", str(path))
            self.assertEqual((rc, err), (0, ""))
            self.assertIn("sha256 ok", out)

        ver_out = io.StringIO()
        with contextlib.redirect_stdout(ver_out), self.assertRaises(SystemExit) as ver_exit:
            main(["--version"])
        self.assertEqual((ver_exit.exception.code, ver_out.getvalue().strip()), (0, __version__))


if __name__ == "__main__":
    unittest.main()
