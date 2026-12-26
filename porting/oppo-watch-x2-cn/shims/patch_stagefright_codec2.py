#!/usr/bin/env python3
"""Patch Android 11 OWW251 libstagefright.so so MediaCodecList continues past missing OMX to Codec2.

On Android 16 SM-L705F vendor (vendor.media.omx=0), android.hardware.media.omx@1.0::IOmxStore/default
no longer exists. In Android 11 libstagefright.so, MediaCodecList inherits virtually from RefBase, so
the Itanium C++ ABI emits TWO identical constructor bodies:
  - C1 complete-object constructor (vaddr 0xa82b8, called by MediaCodecList::getLocalInstance())
    -> loop branch at vaddr 0xa83cc / file offset 0xa73cc
  - C2 base-object constructor (vaddr 0xa89f4)
    -> loop branch at vaddr 0xa8b10 / file offset 0xa7b10

Both constructors loop over [OmxInfoBuilder, Codec2InfoBuilder] and execute:

    blx r2             ; 90 47  r0 = builder->buildMediaCodecList(&writer)
    ldr r1, [sp, #12]  ; 03 99  r1 = this
    cmp r0, #0         ; 00 28
    str r0, [r1, #16]  ; 08 61  this->mInitCheck = r0
    beq <loop_next>    ; f1 d0  only continued if OK -> aborts before Codec2!

Patching BOTH C1 (0xa73cc) and C2 (0xa7b10) from `f1 d0` (beq) to `f1 e7` (unconditional b)
matches Android 12+ behavior: OmxInfoBuilder returns NO_INIT, the loop advances to Codec2InfoBuilder,
which registers all mediaswcodec c2.android.* video/audio codecs and overwrites mInitCheck = OK (0).
"""
from __future__ import annotations

import pathlib
import sys

PATCH_SITES = (
    ("C1 complete-object ctor", 0xA73C4),
    ("C2 base-object ctor", 0xA7B08),
)
# Keep legacy alias for backwards compatibility with earlier tests/callers.
FILE_OFF_START = PATCH_SITES[1][1]
ORIG_SEQ = bytes.fromhex("9047039900280861f1d0")
PATCH_SEQ = bytes.fromhex("9047039900280861f1e7")


def patch_libstagefright(src_path: pathlib.Path, dst_path: pathlib.Path) -> None:
    data = bytearray(src_path.read_bytes())
    max_end = max(off for _, off in PATCH_SITES) + len(ORIG_SEQ)
    if len(data) < max_end or data[:4] != b"\x7fELF":
        raise SystemExit(f"[ERROR] {src_path} is not a valid OWW251 libstagefright.so ELF")

    for label, off in PATCH_SITES:
        cur = bytes(data[off : off + len(ORIG_SEQ)])
        if cur == PATCH_SEQ:
            print(f"[PASS] {dst_path.name} {label} already patched at 0x{off + 8:x} (f1d0 -> f1e7)")
        elif cur == ORIG_SEQ:
            data[off : off + len(PATCH_SEQ)] = PATCH_SEQ
            print(
                f"[PASS] Patched {label} at 0x{off + 8:x} (f1d0 -> f1e7): "
                "MediaCodecList continues past absent OMX to Codec2InfoBuilder"
            )
        else:
            raise SystemExit(
                f"[ERROR] Unexpected bytes at 0x{off:x} ({label}) in {src_path}: "
                f"got {cur.hex()}, expected {ORIG_SEQ.hex()}"
            )

    leftover = data.find(ORIG_SEQ)
    if leftover != -1:
        raise SystemExit(
            f"[ERROR] Unpatched MediaCodecList OMX-abort sequence still present at 0x{leftover:x}!"
        )

    dst_path.parent.mkdir(parents=True, exist_ok=True)
    dst_path.write_bytes(data)


def main() -> int:
    if len(sys.argv) not in (2, 3):
        print(f"Usage: {sys.argv[0]} <src_libstagefright.so> [dst_libstagefright.so]", file=sys.stderr)
        return 2
    src = pathlib.Path(sys.argv[1])
    dst = pathlib.Path(sys.argv[2]) if len(sys.argv) == 3 else src
    patch_libstagefright(src, dst)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
