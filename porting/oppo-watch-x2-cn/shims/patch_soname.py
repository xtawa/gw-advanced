#!/usr/bin/env python3
"""
In-place equal-length ELF DT_SONAME patcher for LLNDK/system forwarding shims.

Replaces an exact NUL-terminated SONAME string in .dynstr with an equal-length
replacement (e.g., `libbinder_ndk.so` -> `libbinder_nd0.so`, `libnativewindow.so`
-> `libnativewindo0.so`, `libvintf.so` -> `libvint0.so`) so the shim library can
dlopen() the original OWW251 library inside the same Bionic linker namespace
without SONAME collision and without shifting any ELF section offsets.
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path


def patch_soname(src: Path, dst: Path, old_name: str, new_name: str) -> None:
    old_b = old_name.encode("ascii") + b"\x00"
    new_b = new_name.encode("ascii") + b"\x00"
    if len(old_b) != len(new_b):
        raise ValueError(f"Equal length required: len({old_name!r})={len(old_name)} != len({new_name!r})={len(new_name)}")

    data = bytearray(src.read_bytes())
    if data[:4] != b"\x7fELF":
        raise ValueError(f"{src}: not an ELF file")

    # Replace exact NUL-preceded or exact string match in .dynstr / string table.
    # For safety, match only exact token bounded by NUL on both sides (or start).
    needle = b"\x00" + old_b
    repl = b"\x00" + new_b
    count = data.count(needle)
    if count == 0:
        raise RuntimeError(f"SONAME {old_name!r} not found as NUL-delimited string in {src}")

    idx = 0
    replaced = 0
    while True:
        pos = data.find(needle, idx)
        if pos < 0:
            break
        data[pos : pos + len(needle)] = repl
        idx = pos + len(repl)
        replaced += 1

    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)
    shutil.copymode(src, dst)
    print(f"[patch_soname] {src.name} -> {dst.name} ({old_name} => {new_name}, {replaced} string occurrences)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("src", type=Path)
    ap.add_argument("dst", type=Path)
    ap.add_argument("old_name")
    ap.add_argument("new_name")
    args = ap.parse_args()
    patch_soname(args.src, args.dst, args.old_name, args.new_name)


if __name__ == "__main__":
    main()
