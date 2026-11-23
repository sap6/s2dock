# SPDX-License-Identifier: GPL-2.0-or-later
"""NSO0 executable parsing and raw LZ4 block decompression.

Layout reference: https://switchbrew.org/wiki/NSO
"""

import hashlib
import struct
from dataclasses import dataclass
from pathlib import Path

HEADER_SIZE = 0x100
SEGMENT_NAMES = ("text", "rodata", "data")


class NsoError(ValueError):
    pass


class LZ4Error(NsoError):
    pass


def _run_len(src: bytes, i: int, token_len: int, extra: int, room: int) -> tuple[int, int]:
    length = token_len + extra
    if token_len == 15:
        while True:
            b = src[i]
            i += 1
            length += b
            if length > room:
                raise LZ4Error("output is larger than the declared size")
            if b != 255:
                break
    if length > room:
        raise LZ4Error("output is larger than the declared size")
    return length, i


def decompress_lz4(src: bytes, size: int) -> bytes:
    """Decode one raw LZ4 block that must expand to `size` bytes."""
    if size < 0:
        raise LZ4Error("negative output size")
    out = bytearray()
    i, n = 0, len(src)
    try:
        while i < n:
            token = src[i]
            length, i = _run_len(src, i + 1, token >> 4, 0, size - len(out))
            if i + length > n:
                raise LZ4Error("literal run goes past the end of the input")
            out += src[i : i + length]
            i += length
            if i >= n:
                break
            offset = src[i] | (src[i + 1] << 8)
            i += 2
            if offset == 0 or offset > len(out):
                raise LZ4Error("match offset points outside the output")
            length, i = _run_len(src, i, token & 15, 4, size - len(out))
            start = len(out) - offset
            if offset >= length:
                out += out[start : start + length]
            else:
                chunk = out[start:]
                reps, rest = divmod(length, offset)
                out += chunk * reps + chunk[:rest]
    except IndexError:
        raise LZ4Error("input is truncated") from None
    if len(out) != size:
        raise LZ4Error(f"expected {size} bytes, got {len(out)}")
    return bytes(out)


@dataclass(frozen=True)
class Segment:
    name: str
    mem_offset: int
    data: bytes
    compressed: bool
    hash_ok: bool

    @property
    def size(self) -> int:
        return len(self.data)


@dataclass(frozen=True)
class Nso:
    module_id: bytes
    segments: dict[str, Segment]
    bss_size: int

    @property
    def build_id(self) -> str:
        """Module ID as Atmosphere prints it: upper-case hex, trailing zero bytes dropped."""
        return (self.module_id.rstrip(b"\x00") or b"\x00").hex().upper()

    @classmethod
    def parse(cls, raw: bytes) -> "Nso":
        if len(raw) < HEADER_SIZE or raw[:4] != b"NSO0":
            raise NsoError("not a valid NSO0 file")
        flags = struct.unpack_from("<I", raw, 0x0C)[0]
        bss_size = struct.unpack_from("<I", raw, 0x3C)[0]
        module_id = raw[0x40:0x60]
        file_sizes = struct.unpack_from("<3I", raw, 0x60)
        segments = {}
        for i, name in enumerate(SEGMENT_NAMES):
            file_off, mem_off, size = struct.unpack_from("<3I", raw, 0x10 + 0x10 * i)
            compressed = bool(flags & (1 << i))
            stored = file_sizes[i] if compressed else size
            if file_off < HEADER_SIZE or file_off + stored > len(raw):
                raise NsoError(f"{name} segment is truncated")
            blob = raw[file_off : file_off + stored]
            if compressed:
                blob = decompress_lz4(blob, size)
            hash_ok = hashlib.sha256(blob).digest() == raw[0xA0 + 0x20 * i : 0xC0 + 0x20 * i]
            if (flags & (1 << (3 + i))) and not hash_ok:
                raise NsoError(f"{name} segment fails its SHA-256 check")
            segments[name] = Segment(name, mem_off, blob, compressed, hash_ok)
        return cls(module_id, segments, bss_size)

    @classmethod
    def load(cls, path) -> "Nso":
        return cls.parse(Path(path).read_bytes())
