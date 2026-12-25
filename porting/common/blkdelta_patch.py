#!/usr/bin/env python3
"""
4 KiB block-deduplicating binary delta patch generator (`BDP1` format).

Designed for incremental DSU image updates on-device (e.g., patching a 1.72 GiB
EROFS+AVB system.img on Galaxy Watch Ultra with a ~30 MiB patch instead of
re-downloading a 1.4 GiB archive).

Format (`BDP1`, little-endian):
  Header (96 bytes):
    4s  magic       = b"BDP1"
    I   block_size  = 4096
    Q   src_size
    Q   dst_size
    32s src_sha256
    32s dst_sha256
    I   num_ops
    I   reserved    = 0
  Operations (num_ops records):
    tag=1 (COPY_SRC):    <BII   (src_blk_idx, blk_count)
    tag=2 (LITERAL_RAW): <BI    (byte_len) + raw bytes
    tag=3 (ZERO_RUN):    <BI    (byte_len)
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys
from typing import Dict, List, Tuple

MAGIC = b"BDP1"
BLOCK_SIZE = 4096
OP_COPY_SRC = 1
OP_LITERAL_RAW = 2
OP_ZERO_RUN = 3


def sha256_file(path: str) -> bytes:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            buf = f.read(1024 * 1024)
            if not buf:
                break
            h.update(buf)
    return h.digest()


def generate_patch(src_path: str, dst_path: str, out_path: str) -> dict:
    src_size = os.path.getsize(src_path)
    dst_size = os.path.getsize(dst_path)
    src_sha = sha256_file(src_path)
    dst_sha = sha256_file(dst_path)

    zero_blk = b"\x00" * BLOCK_SIZE
    zero_digest = hashlib.blake2b(zero_blk, digest_size=16).digest()

    # Index all 4 KiB blocks of src_path: blake2b-128 -> list of block indices (prefer sequential runs)
    # Using blake2b-128 (collision probability < 2^-90 on 400k blocks) + verifying exact bytes on match!
    src_index: Dict[bytes, List[int]] = {}
    n_src_blks = src_size // BLOCK_SIZE
    with open(src_path, "rb") as sf:
        for bi in range(n_src_blks):
            blk = sf.read(BLOCK_SIZE)
            d = hashlib.blake2b(blk, digest_size=16).digest()
            if d == zero_digest and blk == zero_blk:
                continue
            lst = src_index.get(d)
            if lst is None:
                src_index[d] = [bi]
            elif len(lst) < 8:
                lst.append(bi)

    # Stream dst_path block-by-block and build coalesced operations
    ops: List[Tuple[int, int, int, bytes]] = []  # (tag, arg1, arg2, payload)
    copied_bytes = 0
    zero_bytes = 0
    literal_bytes = 0

    with open(src_path, "rb") as sf, open(dst_path, "rb") as df:
        pos = 0
        expected_next_src_blk = -1
        while pos < dst_size:
            chunk = df.read(BLOCK_SIZE)
            if not chunk:
                break
            clen = len(chunk)
            pos += clen

            if clen == BLOCK_SIZE and chunk == zero_blk:
                zero_bytes += BLOCK_SIZE
                expected_next_src_blk = -1
                if ops and ops[-1][0] == OP_ZERO_RUN and ops[-1][1] + BLOCK_SIZE <= 0x7FFFFFFF:
                    t, blen, _, _ = ops[-1]
                    ops[-1] = (t, blen + BLOCK_SIZE, 0, b"")
                else:
                    ops.append((OP_ZERO_RUN, BLOCK_SIZE, 0, b""))
                continue

            matched_src_blk = -1
            if clen == BLOCK_SIZE:
                d = hashlib.blake2b(chunk, digest_size=16).digest()
                cands = src_index.get(d)
                if cands:
                    # Prefer continuing the current contiguous run!
                    ordered = (
                        [expected_next_src_blk] + [c for c in cands if c != expected_next_src_blk]
                        if expected_next_src_blk in cands
                        else cands
                    )
                    for c in ordered:
                        sf.seek(c * BLOCK_SIZE)
                        if sf.read(BLOCK_SIZE) == chunk:
                            matched_src_blk = c
                            break

            if matched_src_blk >= 0:
                copied_bytes += BLOCK_SIZE
                expected_next_src_blk = matched_src_blk + 1
                if (
                    ops
                    and ops[-1][0] == OP_COPY_SRC
                    and ops[-1][1] + ops[-1][2] == matched_src_blk
                ):
                    t, sidx, scnt, _ = ops[-1]
                    ops[-1] = (t, sidx, scnt + 1, b"")
                else:
                    ops.append((OP_COPY_SRC, matched_src_blk, 1, b""))
            else:
                literal_bytes += clen
                expected_next_src_blk = -1
                if ops and ops[-1][0] == OP_LITERAL_RAW and ops[-1][1] + clen <= 4 * 1024 * 1024:
                    t, blen, _, pay = ops[-1]
                    ops[-1] = (t, blen + clen, 0, pay + chunk)
                else:
                    ops.append((OP_LITERAL_RAW, clen, 0, chunk))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as pf:
        pf.write(
            struct.pack(
                "<4sIQQ32s32sII",
                MAGIC,
                BLOCK_SIZE,
                src_size,
                dst_size,
                src_sha,
                dst_sha,
                len(ops),
                0,
            )
        )
        for tag, arg1, arg2, payload in ops:
            if tag == OP_COPY_SRC:
                pf.write(struct.pack("<BII", OP_COPY_SRC, arg1, arg2))
            elif tag == OP_LITERAL_RAW:
                pf.write(struct.pack("<BI", OP_LITERAL_RAW, arg1))
                pf.write(payload)
            elif tag == OP_ZERO_RUN:
                pf.write(struct.pack("<BI", OP_ZERO_RUN, arg1))
            else:
                raise AssertionError(f"Unknown op tag {tag}")

    patch_size = os.path.getsize(out_path)
    stats = {
        "src_size": src_size,
        "dst_size": dst_size,
        "src_sha256": src_sha.hex(),
        "dst_sha256": dst_sha.hex(),
        "patch_size": patch_size,
        "num_ops": len(ops),
        "copied_bytes": copied_bytes,
        "zero_bytes": zero_bytes,
        "literal_bytes": literal_bytes,
    }
    return stats


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate BDP1 4KiB block-dedup binary delta patch")
    ap.add_argument("src", help="Old image file")
    ap.add_argument("dst", help="New image file")
    ap.add_argument("out", help="Output .bdp patch file")
    args = ap.parse_args()
    stats = generate_patch(args.src, args.dst, args.out)
    print(
        f"[BDP1] {args.out}: {stats['patch_size']:,} B "
        f"({stats['patch_size'] / (1024*1024):.2f} MiB) | "
        f"ops={stats['num_ops']:,} copied={stats['copied_bytes'] / (1024*1024):.1f} MiB "
        f"zero={stats['zero_bytes'] / (1024*1024):.1f} MiB "
        f"literal={stats['literal_bytes'] / (1024*1024):.2f} MiB"
    )
    print(f"  src_sha256={stats['src_sha256']}")
    print(f"  dst_sha256={stats['dst_sha256']}")


if __name__ == "__main__":
    main()
