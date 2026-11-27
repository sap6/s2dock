# SPDX-License-Identifier: GPL-2.0-or-later
"""ctypes wrapper around runtime/resolver/resolve.c (compiled on first use)."""

import ctypes
import functools
import hashlib
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from .nso import Nso

_CHECKOUT_RUNTIME = Path(__file__).resolve().parent.parent / "runtime" / "resolver"
RUNTIME = _CHECKOUT_RUNTIME if _CHECKOUT_RUNTIME.is_dir() else Path(__file__).resolve().parent / "_runtime"
SOURCES = (RUNTIME / "resolve.c", RUNTIME / "resolve.h")
_REQUIRED_DEFINES = (
    "S2DOCK_CHANGES",
    "S2DOCK_ETH_CHANGES",
    "S2DOCK_NV_CHANGES",
    "S2DOCK_OMM_CHANGES",
    "S2DOCK_MAX_WORDS",
)


class ResolveError(ValueError):
    pass


def _defines(header_text: str | None = None) -> dict[str, int]:
    if header_text is None:
        if not SOURCES[1].exists():
            raise ResolveError(f"missing resolver header: {SOURCES[1]}")
        header_text = SOURCES[1].read_text(encoding="utf-8")
    found = {
        name: int(value, 0)
        for name, value in re.findall(r"^#define\s+(S2DOCK_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b", header_text, re.MULTILINE)
    }
    missing = [name for name in _REQUIRED_DEFINES if found.get(name, 0) <= 0]
    if missing:
        raise ResolveError(f"missing or invalid constants in resolve.h: {', '.join(missing)}")
    return found


_COUNTS = _defines()
TARGETS = {
    "usb": ("s2dock_resolve", _COUNTS["S2DOCK_CHANGES"]),
    "eth": ("s2dock_resolve_eth", _COUNTS["S2DOCK_ETH_CHANGES"]),
    "nvservices": ("s2dock_resolve_nv", _COUNTS["S2DOCK_NV_CHANGES"]),
    "omm": ("s2dock_resolve_omm", _COUNTS["S2DOCK_OMM_CHANGES"]),
}
S2DOCK_MAX_WORDS = _COUNTS["S2DOCK_MAX_WORDS"]


@dataclass(frozen=True)
class Change:
    name: str
    offset: int  # module-relative
    before: bytes
    after: bytes


@dataclass(frozen=True)
class ResolveResult:
    target: str
    text: bytes
    changes: list[Change]
    left_out: str | None = None
    omm_bytes: tuple[int, int | None] | None = None

    @property
    def patched(self) -> bytes:
        return apply_changes(self.text, self.changes)


class _RawChange(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("offset", ctypes.c_uint64),
        ("count", ctypes.c_uint32),
        ("words", ctypes.c_uint32 * S2DOCK_MAX_WORDS),
    ]


def find_compiler() -> str | None:
    """The C compiler used for the resolver, or None when there is none."""
    cc = os.environ.get("CC")
    return (shutil.which(cc) if cc else None) or next(filter(None, map(shutil.which, ("cc", "gcc", "clang"))), None)


@functools.cache
def _library() -> ctypes.CDLL:
    compiler = find_compiler()
    if not compiler or not all(s.exists() for s in SOURCES):
        raise ResolveError("building the resolver needs a C compiler and resolve.c / resolve.h")
    extra_flags = tuple(shlex.split(os.environ.get("S2DOCK_CFLAGS", "")))
    if os.environ.get("S2DOCK_SANITIZE"):
        extra_flags = ("-fsanitize=undefined", "-fsanitize-trap=undefined", *extra_flags)
    hasher = hashlib.sha256()
    for s in SOURCES:
        hasher.update(s.read_bytes())
    hasher.update("\0".join((compiler, os.path.realpath(compiler), *extra_flags)).encode())
    digest = hasher.hexdigest()[:16]
    cache = Path(os.environ.get("XDG_CACHE_HOME") or (Path.home() / ".cache")) / "s2dock"
    so = cache / f"resolve-{sys.platform}-{platform.machine()}-{digest}.so"
    if not so.exists():
        cache.mkdir(parents=True, exist_ok=True)
        fresh = cache / f"{so.name}.{os.getpid()}"
        try:
            build = subprocess.run(
                [compiler, "-std=c99", "-O2", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                 *extra_flags, "-o", str(fresh), str(SOURCES[0])],
                check=False, capture_output=True, text=True,
            )
            if build.returncode:
                raise ResolveError(f"the resolver does not compile:\n{build.stderr}")
            os.replace(fresh, so)
        finally:
            fresh.unlink(missing_ok=True)
    lib = ctypes.CDLL(str(so))
    base_args = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.POINTER(_RawChange)]
    for target, (name, _) in TARGETS.items():
        fn = getattr(lib, name)
        extra = [ctypes.POINTER(ctypes.c_uint64)] if target == "omm" else []
        fn.argtypes = [*base_args, *extra, ctypes.POINTER(ctypes.c_char_p)]
        fn.restype = ctypes.c_int
    return lib


PAGE = 0x1000


def mapped(text: bytes) -> bytes:
    """The text segment as the loader maps it: padded with zeros to a whole page."""
    rem = -len(text) % PAGE
    return text + bytes(rem) if rem else text


def apply_changes(text: bytes, changes: list[Change]) -> bytes:
    buf = bytearray(mapped(text))
    for c in changes:
        buf[c.offset : c.offset + len(c.after)] = c.after
    return bytes(buf)


def resolve_detailed(data: bytes, target: str = "usb") -> ResolveResult:
    """Resolve one module's text segment in a single pass, returning changes, notes and omm offsets."""
    if len(data) % 4:
        raise ResolveError("the text segment size is not a multiple of 4 bytes")
    if target not in TARGETS:
        raise ResolveError(f"unknown target module: {target}")
    padded = mapped(data)
    name, n_changes = TARGETS[target]
    # Zero-copy cast relies on CPython's PyBytesObject buffer being >=4-byte aligned.
    words = ctypes.cast(padded, ctypes.POINTER(ctypes.c_uint32))
    out = (_RawChange * n_changes)()
    error = ctypes.c_char_p()
    flags = (ctypes.c_uint64 * 2)() if target == "omm" else None
    rc = getattr(_library(), name)(words, len(padded) // 4, out, *([flags] if flags is not None else []), ctypes.byref(error))
    message = error.value.decode() if error.value else None
    if rc:
        raise ResolveError(message or "resolver failed")
    omm_pair = (int(flags[0]), int(flags[1]) or None) if flags is not None and flags[0] else None
    changes = [
        Change(c.name.decode(), c.offset, padded[c.offset : c.offset + 4 * c.count], bytes(c.words)[: 4 * c.count])
        for c in out if c.count
    ]
    return ResolveResult(target=target, text=padded, changes=changes, left_out=message, omm_bytes=omm_pair)


def resolve_text(data: bytes, target: str = "usb") -> list[Change]:
    """The changes for one module's text segment, mapped to a whole page."""
    return resolve_detailed(data, target).changes


def resolve_nso(nso: Nso, module: str = "auto") -> ResolveResult:
    """Resolve `nso` in a single pass as `module`, or as the first matching target."""
    text = nso.segments["text"]
    if text.mem_offset:
        raise ResolveError("the text segment does not start at module offset 0")
    if len(text.data) % 4:
        raise ResolveError("the text segment size is not a multiple of 4 bytes")
    padded = mapped(text.data)
    if module != "auto":
        return resolve_detailed(padded, module)
    errors = []
    for target in TARGETS:
        try:
            return resolve_detailed(padded, target)
        except ResolveError as error:
            errors.append(f"{target}: {error}")
    raise ResolveError("; ".join(errors)) from None
