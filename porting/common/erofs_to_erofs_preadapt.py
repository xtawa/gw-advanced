#!/usr/bin/env python3
"""
Lossless Android uncompressed EROFS -> LZ4HC EROFS pre-adaptation builder (no root required).

Reads an uncompressed Android EROFS partition image directly at the filesystem
structure level (superblock, compact/extended inodes, FLAT_PLAIN / FLAT_INLINE /
CHUNK_BASED data layouts, inline & shared xattrs including security.selinux and
binary security.capability, symlinks, directories), applies declarative
pre-adaptation patches (deletions, mount-point dirs, overlay files, build.prop
overrides), streams a strict POSIX PAX tar archive, and packs a Linux 6.1
compatible LZ4HC EROFS image via `mkfs.erofs --tar=f -zlz4hc,9`.
"""

from __future__ import annotations

import argparse
import json
import os
import stat
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ext4_to_erofs_preadapt import is_deleted, patch_build_prop, write_pax_entry

EROFS_SUPER_MAGIC = 0xE0F5E1E2
EROFS_INODE_FLAT_PLAIN = 0
EROFS_INODE_FLAT_INLINE = 2
EROFS_INODE_CHUNK_BASED = 4

EROFS_XATTR_PREFIXES = {
    0: b"",
    1: b"user.",
    2: b"system.posix_acl_access",
    3: b"system.posix_acl_default",
    4: b"trusted.",
    5: b"lustre.",
    6: b"security.",
}


class ErofsImage:
    def __init__(self, path: str) -> None:
        self.path = path
        self.fp = open(path, "rb")
        self.fp.seek(1024)
        sb = self.fp.read(128)
        (
            magic,
            self.checksum,
            self.feature_compat,
            blkszbits,
            self.sb_extslots,
            self.root_nid,
            self.inos,
            self.build_time,
            self.build_time_nsec,
            self.blocks,
            self.meta_blkaddr,
            self.xattr_blkaddr,
        ) = struct.unpack_from("<IIIBBHQQIIII", sb, 0)
        if magic != EROFS_SUPER_MAGIC:
            raise ValueError(f"{path}: not an EROFS image (magic={hex(magic)})")
        self.blkszbits = blkszbits
        self.block_size = 1 << blkszbits
        self.feature_incompat = struct.unpack_from("<I", sb, 80)[0]
        self.xattr_prefix_count = sb[124]
        self.xattr_prefix_start = struct.unpack_from("<I", sb, 124)[0] >> 8
        self.long_xattr_prefixes: List[Tuple[int, bytes]] = []
        if self.xattr_prefix_count > 0:
            # Parse long xattr prefixes if present (Linux 6.4+ EROFS)
            pos = self.meta_blkaddr * self.block_size + self.xattr_prefix_start * 4
            for _ in range(self.xattr_prefix_count):
                self.fp.seek(pos)
                plen = struct.unpack("<I", self.fp.read(4))[0]
                b = self.fp.read(plen)
                base_idx = b[0]
                infix = b[1:]
                self.long_xattr_prefixes.append((base_idx, infix))
                pos = (pos + 4 + plen + 3) & ~3

    def close(self) -> None:
        self.fp.close()

    def _xattr_key(self, name_index: int, suffix: bytes) -> bytes:
        if name_index & 0x80:
            idx = name_index & 0x7F
            base_idx, infix = self.long_xattr_prefixes[idx]
            return EROFS_XATTR_PREFIXES[base_idx] + infix + suffix
        return EROFS_XATTR_PREFIXES[name_index] + suffix

    def read_inode(self, nid: int) -> dict:
        off = self.meta_blkaddr * self.block_size + nid * 32
        self.fp.seek(off)
        raw = self.fp.read(64)
        i_format = struct.unpack_from("<H", raw, 0)[0]
        version = i_format & 1
        layout = (i_format >> 1) & 7

        if version == 0:
            # struct erofs_inode_compact (32 bytes)
            isize = 32
            (
                i_xattr_icount,
                i_mode,
                i_nlink,
                i_size,
                _i_reserved,
                i_u,
                i_ino,
                i_uid,
                i_gid,
                _i_reserved2,
            ) = struct.unpack_from("<HHHIIIIHHI", raw, 2)
        else:
            # struct erofs_inode_extended (64 bytes)
            isize = 64
            (
                i_xattr_icount,
                i_mode,
                _i_reserved,
                i_size,
                i_u,
                i_ino,
                i_uid,
                i_gid,
                _i_mtime,
                _i_mtime_nsec,
                i_nlink,
            ) = struct.unpack_from("<HHHQIIIIQII", raw, 2)

        xattr_sz = 0 if i_xattr_icount == 0 else (i_xattr_icount - 1) * 4 + 12
        xattrs: Dict[bytes, bytes] = {}
        if xattr_sz > 0:
            self.fp.seek(off + isize)
            xb = self.fp.read(xattr_sz)
            _h_name_filter, h_shared_count = struct.unpack_from("<IB", xb, 0)
            pos = 12
            for _ in range(h_shared_count):
                shared_id = struct.unpack_from("<I", xb, pos)[0]
                pos += 4
                self.fp.seek(self.xattr_blkaddr * self.block_size + shared_id * 4)
                nlen, nidx, vlen = struct.unpack("<BBH", self.fp.read(4))
                kv = self.fp.read(nlen + vlen)
                xattrs[self._xattr_key(nidx, kv[:nlen])] = kv[nlen:]
            while pos + 4 <= len(xb):
                nlen, nidx, vlen = struct.unpack_from("<BBH", xb, pos)
                kv = xb[pos + 4 : pos + 4 + nlen + vlen]
                xattrs[self._xattr_key(nidx, kv[:nlen])] = kv[nlen:]
                pos += (4 + nlen + vlen + 3) & ~3

        return {
            "nid": nid,
            "off": off,
            "isize": isize,
            "xattr_sz": xattr_sz,
            "layout": layout,
            "mode": i_mode,
            "size": i_size,
            "i_u": i_u,
            "ino": i_ino,
            "uid": i_uid,
            "gid": i_gid,
            "nlink": i_nlink,
            "xattrs": xattrs,
        }

    def read_data(self, ino: dict) -> bytes:
        size = ino["size"]
        if size == 0:
            return b""
        layout = ino["layout"]
        blksz = self.block_size

        if layout == EROFS_INODE_FLAT_PLAIN:
            self.fp.seek(ino["i_u"] * blksz)
            return self.fp.read(size)
        elif layout == EROFS_INODE_FLAT_INLINE:
            full_blks = size // blksz
            tail = size % blksz
            out = bytearray()
            if full_blks > 0:
                self.fp.seek(ino["i_u"] * blksz)
                out.extend(self.fp.read(full_blks * blksz))
            if tail > 0:
                self.fp.seek(ino["off"] + ino["isize"] + ino["xattr_sz"])
                out.extend(self.fp.read(tail))
            return bytes(out)
        elif layout == EROFS_INODE_CHUNK_BASED:
            chunkformat = ino["i_u"] & 0xFFFF
            chunkbits = self.blkszbits + (chunkformat & 0x1F)
            chunksize = 1 << chunkbits
            use_indexes = bool(chunkformat & 0x20)
            nchunks = (size + chunksize - 1) // chunksize
            # Chunk map starts right after inode + xattrs, 4/8-byte aligned
            map_off = ino["off"] + ino["isize"] + ino["xattr_sz"]
            if use_indexes:
                map_off = (map_off + 7) & ~7
            else:
                map_off = (map_off + 3) & ~3
            self.fp.seek(map_off)
            out = bytearray()
            rem = size
            for _ in range(nchunks):
                take = min(rem, chunksize)
                if use_indexes:
                    _adv, _devid, blkaddr = struct.unpack("<HHI", self.fp.read(8))
                else:
                    blkaddr = struct.unpack("<I", self.fp.read(4))[0]
                if blkaddr == 0xFFFFFFFF:
                    out.extend(b"\x00" * take)
                else:
                    cur = self.fp.tell()
                    self.fp.seek(blkaddr * blksz)
                    out.extend(self.fp.read(take))
                    self.fp.seek(cur)
                rem -= take
            return bytes(out)
        else:
            raise NotImplementedError(
                f"Unsupported EROFS data layout={layout} for nid={ino['nid']} "
                f"(compressed source EROFS requires lz4 decompression)"
            )

    def iter_dir(self, ino: dict) -> List[Tuple[str, int, int]]:
        data = self.read_data(ino)
        blksz = self.block_size
        res: List[Tuple[str, int, int]] = []
        for blk_off in range(0, len(data), blksz):
            chunk = data[blk_off : blk_off + blksz]
            if len(chunk) < 12:
                break
            first_nameoff = struct.unpack_from("<H", chunk, 8)[0]
            if first_nameoff < 12 or first_nameoff > len(chunk):
                raise RuntimeError(f"Invalid EROFS dirent first_nameoff={first_nameoff} in nid={ino['nid']}")
            n_ent = first_nameoff // 12
            for i in range(n_ent):
                cnid, noff, ftype, _res = struct.unpack_from("<QHBB", chunk, i * 12)
                if i + 1 < n_ent:
                    end = struct.unpack_from("<H", chunk, (i + 1) * 12 + 8)[0]
                else:
                    end = len(chunk)
                raw_name = chunk[noff:end].split(b"\x00", 1)[0]
                name = raw_name.decode("utf-8", errors="surrogateescape")
                if name not in (".", ".."):
                    res.append((name, cnid, ftype))
        return res


def build_partition(
    src_erofs: str,
    out_erofs: str,
    part_cfg: dict,
    overlay_base_dir: str,
    compress: str = "lz4hc,9",
    verify: bool = True,
) -> dict:
    delete_list = [p.strip("/") for p in part_cfg.get("delete_paths", [])]
    delete_set = set(delete_list)
    delete_prefixes = tuple(p + "/" for p in delete_list)

    prop_patches: Dict[str, dict] = {
        k.strip("/"): v for k, v in part_cfg.get("prop_patches", {}).items()
    }
    add_dirs: List[dict] = part_cfg.get("add_dirs", [])
    add_files: List[dict] = part_cfg.get("add_files", [])
    replace_files_set = {f["path"].strip("/") for f in add_files}
    replace_dirs_set = {d["path"].strip("/") for d in add_dirs}
    vol_label = part_cfg.get("label", "")

    img = ErofsImage(src_erofs)
    stats = {
        "source_erofs": src_erofs,
        "output_erofs": out_erofs,
        "dirs_written": 0,
        "files_written": 0,
        "symlinks_written": 0,
        "deleted_count": 0,
        "patched_props": [],
        "added_dirs": [],
        "added_files": [],
        "capabilities_preserved": 0,
    }

    with tempfile.NamedTemporaryFile(prefix="erofs2erofs_pax_", suffix=".tar", delete=False) as tf:
        tar_path = tf.name

    try:
        with open(tar_path, "wb") as out_fp:
            root_ino = img.read_inode(img.root_nid)
            write_pax_entry(
                out_fp,
                "./",
                mode=root_ino["mode"],
                uid=root_ino["uid"],
                gid=root_ino["gid"],
                typeflag=b"5",
                xattrs=root_ino["xattrs"],
                mtime=0,
            )

            def walk(ino_dict: dict, prefix: str) -> None:
                entries = sorted(img.iter_dir(ino_dict), key=lambda x: x[0])
                for name, child_nid, _ftype in entries:
                    if prefix == "" and name == "lost+found":
                        continue
                    rel = f"{prefix}/{name}" if prefix else name
                    if is_deleted(rel, delete_set, delete_prefixes):
                        stats["deleted_count"] += 1
                        continue
                    if rel in replace_dirs_set or rel in replace_files_set:
                        stats["deleted_count"] += 1
                        continue

                    cino = img.read_inode(child_nid)
                    mode = cino["mode"]
                    xattrs = cino["xattrs"]
                    if b"security.capability" in xattrs:
                        stats["capabilities_preserved"] += 1

                    if stat.S_ISDIR(mode):
                        write_pax_entry(
                            out_fp,
                            rel + "/",
                            mode=mode,
                            uid=cino["uid"],
                            gid=cino["gid"],
                            typeflag=b"5",
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["dirs_written"] += 1
                        walk(cino, rel)
                    elif stat.S_ISLNK(mode):
                        target = img.read_data(cino).decode("utf-8", errors="surrogateescape")
                        write_pax_entry(
                            out_fp,
                            rel,
                            mode=mode,
                            uid=cino["uid"],
                            gid=cino["gid"],
                            typeflag=b"2",
                            linkname=target,
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["symlinks_written"] += 1
                    elif stat.S_ISREG(mode):
                        data = img.read_data(cino)
                        if rel in prop_patches:
                            data = patch_build_prop(data, prop_patches[rel])
                            stats["patched_props"].append(rel)
                        write_pax_entry(
                            out_fp,
                            rel,
                            mode=mode,
                            uid=cino["uid"],
                            gid=cino["gid"],
                            typeflag=b"0",
                            data=data,
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["files_written"] += 1
                    else:
                        raise RuntimeError(f"Unsupported file type mode={oct(mode)} at {rel}")

            walk(root_ino, "")

            for d in add_dirs:
                rel = d["path"].strip("/")
                mode = int(str(d["mode"]), 8) if isinstance(d["mode"], str) else int(d["mode"])
                xattrs = {b"security.selinux": d["selinux"].encode("utf-8")}
                write_pax_entry(
                    out_fp,
                    rel + "/",
                    mode=mode,
                    uid=int(d.get("uid", 0)),
                    gid=int(d.get("gid", 0)),
                    typeflag=b"5",
                    xattrs=xattrs,
                    mtime=0,
                )
                stats["added_dirs"].append(rel)
                stats["dirs_written"] += 1

            for fspec in add_files:
                rel = fspec["path"].strip("/")
                src_file = os.path.join(overlay_base_dir, fspec["source"])
                data = open(src_file, "rb").read()
                mode = int(str(fspec["mode"]), 8) if isinstance(fspec["mode"], str) else int(fspec["mode"])
                xattrs = {b"security.selinux": fspec["selinux"].encode("utf-8")}
                write_pax_entry(
                    out_fp,
                    rel,
                    mode=mode,
                    uid=int(fspec.get("uid", 0)),
                    gid=int(fspec.get("gid", 0)),
                    typeflag=b"0",
                    data=data,
                    xattrs=xattrs,
                    mtime=0,
                )
                stats["added_files"].append(rel)
                stats["files_written"] += 1

            out_fp.write(b"\x00" * 1024)

        img.close()

        os.makedirs(os.path.dirname(os.path.abspath(out_erofs)), exist_ok=True)
        cmd = ["mkfs.erofs", "--tar=f", f"-z{compress}", "-T0", "--quiet"]
        if vol_label:
            cmd.extend(["-L", vol_label[:16]])
        cmd.extend([out_erofs, tar_path])
        subprocess.run(cmd, check=True)

        stats["output_bytes"] = os.path.getsize(out_erofs)
        stats["source_bytes"] = os.path.getsize(src_erofs)

        if verify:
            subprocess.run(["fsck.erofs", "--extract", out_erofs], check=True, stdout=subprocess.DEVNULL)
            sb_out = subprocess.check_output(["dump.erofs", "-s", out_erofs], text=True)
            stats["erofs_superblock"] = sb_out.strip()
            for rel in stats["added_dirs"] + stats["added_files"]:
                out = subprocess.check_output(["dump.erofs", f"--path=/{rel}", out_erofs], text=True)
                if "Xattr size: 0" in out:
                    raise RuntimeError(f"Verification failed: /{rel} has 0 xattrs in {out_erofs}")
            root_out = subprocess.check_output(["dump.erofs", "--path=/", out_erofs], text=True)
            if "Xattr size: 0" in root_out:
                raise RuntimeError(f"Verification failed: root / has 0 xattrs in {out_erofs}")

        return stats
    finally:
        if os.path.exists(tar_path):
            os.remove(tar_path)


def main() -> None:
    ap = argparse.ArgumentParser(description="Lossless Android uncompressed EROFS -> LZ4HC EROFS pre-adaptation builder")
    ap.add_argument("--config", required=True, help="Path to preadapt_config.json")
    ap.add_argument("--partition", required=True, help="Partition key in config (system, system_ext, product)")
    ap.add_argument("--src", required=True, help="Source uncompressed EROFS image")
    ap.add_argument("--out", required=True, help="Output compressed EROFS image")
    ap.add_argument("--compress", default="lz4hc,9", help="mkfs.erofs -z compressor (default: lz4hc,9)")
    ap.add_argument("--no-verify", action="store_true", help="Skip fsck.erofs / dump.erofs verification")
    args = ap.parse_args()

    cfg = json.load(open(args.config, "r", encoding="utf-8"))
    if args.partition not in cfg["partitions"]:
        sys.exit(f"Partition '{args.partition}' not found in {args.config}")

    overlay_base = os.path.dirname(os.path.abspath(args.config))
    res = build_partition(
        src_erofs=args.src,
        out_erofs=args.out,
        part_cfg=cfg["partitions"][args.partition],
        overlay_base_dir=overlay_base,
        compress=args.compress,
        verify=not args.no_verify,
    )
    print(json.dumps(res, indent=2))


if __name__ == "__main__":
    main()
