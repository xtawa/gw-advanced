#!/usr/bin/env python3
"""Patch Android 11 OWW251 libstagefright.so so MediaCodecList continues past missing OMX to Codec2.

On Android 16 SM-L705F vendor (vendor.media.omx=0), android.hardware.media.omx@1.0::IOmxStore/default
no longer exists. In Android 11 libstagefright.so, MediaCodecList::MediaCodecList loops over
[OmxInfoBuilder, Codec2InfoBuilder] and executes:

    0xa8b08: 90 47        blx r2             ; r0 = builder->buildMediaCodecList(&writer)
    0xa8b0a: 03 99        ldr r1, [sp, #12]  ; r1 = this
    0xa8b0c: 00 28        cmp r0, #0
    0xa8b0e: 08 61        str r0, [r1, #16]  ; this->mInitCheck = r0
    0xa8b10: f1 d0        beq 0xa8af6        ; only continued if OK -> aborts before Codec2!

Patching file offset 0xa7b10 (vaddr 0xa8b10) from `f1 d0` (beq 0xa8af6) to `f1 e7` (b 0xa8af6)
matches Android 12+ behavior: OmxInfoBuilder returns NO_INIT, the loop advances to Codec2InfoBuilder,
which registers all mediaswcodec c2.android.* video/audio codecs and sets mInitCheck = OK (0).
"""
from __future__ import annotations

import pathlib
import sys

FILE_OFF_START = 0xA7B08
ORIG_SEQ = bytes.fromhex("9047039900280861f1d0")
PATCH_SEQ = bytes.fromhex("9047039900280861f1e7")


def patch_libstagefright(src_path: pathlib.Path, dst_path: pathlib.Path) -> None:
    data = bytearray(src_path.read_bytes())
    if len(data) < FILE_OFF_START + len(ORIG_SEQ) or data[:4] != b"\x7fELF":
        raise SystemExit(f"[ERROR] {src_path} is not a valid OWW251 libstagefright.so ELF")

    cur = bytes(data[FILE_OFF_START : FILE_OFF_START + len(ORIG_SEQ)])
    if cur == PATCH_SEQ:
        print(f"[PASS] {dst_path.name} already patched at 0x{FILE_OFF_START + 8:x} (f1d0 -> f1e7)")
    elif cur == ORIG_SEQ:
        data[FILE_OFF_START : FILE_OFF_START + len(PATCH_SEQ)] = PATCH_SEQ
        print(
            f"[PASS] Patched 0x{FILE_OFF_START + 8:x} (f1d0 -> f1e7): "
            "MediaCodecList::MediaCodecList continues past absent OMX to Codec2InfoBuilder"
        )
    else:
        raise SystemExit(
            f"[ERROR] Unexpected bytes at 0x{FILE_OFF_START:x} in {src_path}: "
            f"got {cur.hex()}, expected {ORIG_SEQ.hex()}"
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
