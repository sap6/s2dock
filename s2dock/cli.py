# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
import sys

from . import __version__
from .nso import Nso, NsoError


def cmd_info(args) -> int:
    nso = Nso.load(args.nso)
    print(f"build id  {nso.build_id}")
    print(f"bss       {nso.bss_size:#x}")
    for seg in nso.segments.values():
        print(f"{seg.name:<9} {seg.mem_offset:#010x}  size {seg.size:#x}  "
              f"{'lz4' if seg.compressed else 'raw'}  sha256 {'ok' if seg.hash_ok else 'MISMATCH'}")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="s2dock",
        description="Inspect Switch NSO0 system module dumps.",
    )
    parser.add_argument("--version", action="version", version=__version__)
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("info", help="show build id and segment layout")
    p.add_argument("nso")
    p.set_defaults(func=cmd_info)

    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (NsoError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
