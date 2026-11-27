# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
import sys

from . import __version__, resolver
from .nso import Nso, NsoError


def _disassembler():
    try:
        import capstone
    except ImportError:
        return None
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    md.skipdata = True
    return md


def _disassemble(md, text: bytes, start: int, end: int, marked: range) -> list[str]:
    return [
        f"  {'>' if insn.address in marked else ' '} {insn.address:08x}  {insn.bytes.hex(' ')}  {insn.mnemonic} {insn.op_str}"
        for insn in md.disasm(text[start:end], start)
    ]


def _info_one(path: str) -> None:
    nso = Nso.load(path)
    print(f"build id  {nso.build_id}")
    print(f"bss       {nso.bss_size:#x}")
    for seg in nso.segments.values():
        print(f"{seg.name:<9} {seg.mem_offset:#010x}  size {seg.size:#x}  "
              f"{'lz4' if seg.compressed else 'raw'}  sha256 {'ok' if seg.hash_ok else 'MISMATCH'}")


def _non_negative_int(raw: str) -> int:
    try:
        if (v := int(raw)) >= 0:
            return v
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("must be a non-negative integer")


def _check_one(path: str, module: str, disasm: int | None, md, warned: list[bool]) -> None:
    nso = Nso.load(path)
    res = resolver.resolve_nso(nso, module)
    found = f"left out: {res.left_out}" if res.left_out else "all sites found"
    print(f"build id {nso.build_id} ({res.target}): {found}; the boot module would write")
    if res.target == "omm":
        if res.omm_bytes:
            sleep, tv = res.omm_bytes
            where = f"the sleep byte at module offset {sleep:#x}" + (f" and the TV switch-on byte at {tv:#x}" if tv else "")
        else:
            where = "no byte: the setup's object register not found"
        print(f"(only when powered on in the Switch 2 dock; also clears {where})")
    if disasm is not None and md is None and not warned[0]:
        print("(install capstone for disassembly)")
        warned[0] = True
    patched = res.patched if md else b""
    for c in res.changes:
        print(f"{c.name:<40} {c.offset:08x}  {c.before.hex(' ')} -> {c.after.hex(' ')}")
        if md is None:
            continue
        start, end = c.offset, c.offset + len(c.after)
        lo, hi = max(0, start - disasm * 4), min(len(res.text), end + disasm * 4)
        for title, src in (("before", res.text), ("after", patched)):
            print(f"  {title}:\n" + "\n".join(_disassemble(md, src, lo, hi, range(start, end))))


def _run_many(paths: list[str], fn) -> int:
    rc = 0
    multiple = len(paths) > 1
    for i, path in enumerate(paths):
        if multiple:
            if i:
                print()
            print(f"==> {path} <==")
        try:
            fn(path)
        except (NsoError, resolver.ResolveError, OSError) as exc:
            prefix = f"{path}: " if multiple else ""
            print(f"error: {prefix}{exc}", file=sys.stderr)
            rc = 1
    return rc


def cmd_info(args) -> int:
    return _run_many(args.nso, _info_one)


def cmd_check(args) -> int:
    md = _disassembler() if args.disasm is not None else None
    warned = [False]
    return _run_many(args.nso, lambda path: _check_one(path, args.module, args.disasm, md, warned))


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="s2dock",
        description="Inspect a dump of the usb, eth, nvservices or omm system module and check that the boot module can patch it.",
    )
    parser.add_argument("--version", action="version", version=__version__)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("info", help="show build id and segment layout")
    p.add_argument("nso", nargs="+")
    p.set_defaults(func=cmd_info)

    p = sub.add_parser(
        "check",
        help="locate the patch sites and show what the boot module would write",
        description="Resolves patch sites using the boot module's own C resolver "
        "(runtime/resolver/resolve.c, compiled with the system C compiler on first use).",
    )
    p.add_argument("nso", nargs="+")
    p.add_argument("--module", choices=("auto", *resolver.TARGETS), default="auto",
                   help="which system module to resolve as (default: auto, which tries each in turn)")
    p.add_argument("--disasm", type=_non_negative_int, default=None, metavar="N",
                   help="disassemble each change before and after, with N instructions around it")
    p.set_defaults(func=cmd_check)

    args = parser.parse_args(argv)
    return args.func(args)
