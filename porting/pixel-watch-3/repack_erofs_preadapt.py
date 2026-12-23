#!/usr/bin/env python3
"""
Lossless compressed-or-uncompressed EROFS -> LZ4HC EROFS pre-adaptation repacker (no root required).

Reads every inode's exact UID, GID, mode, symlink target, and raw xattrs (including
security.selinux and binary 20-byte security.capability) directly from the source EROFS
filesystem metadata via `ErofsImage`. For LZ4/LZ4HC compressed regular files (EROFS
VLE layouts), reads the decompressed payload from a temporary `fsck.erofs --extract`
tree while strictly preserving all source EROFS metadata, applies declarative v0.3
patches from `preadapt_config.json`, streams a POSIX PAX tar archive, and packs a
Linux 6.1 compatible LZ4HC EROFS image via `mkfs.erofs --tar=f -zlz4hc,9 -T0`.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from typing import Dict, List

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
COMMON_DIR = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "common"))
sys.path.insert(0, COMMON_DIR)

from erofs_to_erofs_preadapt import (  # noqa: E402
    EROFS_INODE_CHUNK_BASED,
    EROFS_INODE_FLAT_INLINE,
    EROFS_INODE_FLAT_PLAIN,
    ErofsImage,
)
from ext4_to_erofs_preadapt import is_deleted, patch_build_prop, write_pax_entry  # noqa: E402

UNCOMPRESSED_LAYOUTS = (
    EROFS_INODE_FLAT_PLAIN,
    EROFS_INODE_FLAT_INLINE,
    EROFS_INODE_CHUNK_BASED,
)


def repack_partition(
    src_erofs: str,
    out_erofs: str,
    part_cfg: dict,
    overlay_base_dir: str,
    compress: str = "lz4hc,9",
    verify: bool = True,
    pre_extracted_dir: str | None = None,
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
        "compressed_source_files_read": 0,
        "symlinks_written": 0,
        "deleted_count": 0,
        "patched_props": [],
        "added_dirs": [],
        "added_files": [],
        "capabilities_preserved": 0,
    }

    owned_extract_dir = None
    extract_dir = pre_extracted_dir
    with tempfile.NamedTemporaryFile(prefix="pw3_repack_pax_", suffix=".tar", delete=False) as tf:
        tar_path = tf.name

    try:
        def ensure_extracted() -> str:
            nonlocal extract_dir, owned_extract_dir
            if extract_dir is None:
                owned_extract_dir = tempfile.mkdtemp(prefix="pw3_erofs_extract_")
                subprocess.run(
                    ["fsck.erofs", f"--extract={owned_extract_dir}", "--overwrite", src_erofs],
                    check=True,
                    stdout=subprocess.DEVNULL,
                )
                extract_dir = owned_extract_dir
            return extract_dir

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
                        if cino["layout"] in UNCOMPRESSED_LAYOUTS:
                            data = img.read_data(cino)
                        else:
                            ex_root = ensure_extracted()
                            disk_path = os.path.join(ex_root, rel)
                            with open(disk_path, "rb") as dfp:
                                data = dfp.read()
                            if len(data) != cino["size"]:
                                raise RuntimeError(
                                    f"Size mismatch for compressed {rel}: erofs={cino['size']} extracted={len(data)}"
                                )
                            stats["compressed_source_files_read"] += 1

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
                with open(src_file, "rb") as sfp:
                    data = sfp.read()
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
        if stats["output_bytes"] % 4096 != 0:
            raise RuntimeError(f"Output EROFS {out_erofs} is not 4096-byte aligned: {stats['output_bytes']}")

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
        if owned_extract_dir and os.path.isdir(owned_extract_dir):
            shutil.rmtree(owned_extract_dir, ignore_errors=True)


def main() -> None:
    ap = argparse.ArgumentParser(description="Lossless EROFS -> LZ4HC EROFS pre-adaptation repacker")
    ap.add_argument("--config", required=True, help="Path to preadapt_config.json")
    ap.add_argument("--partition", required=True, help="Partition key in config (system, system_ext, product)")
    ap.add_argument("--src", required=True, help="Source EROFS image (compressed or uncompressed)")
    ap.add_argument("--out", required=True, help="Output compressed EROFS image")
    ap.add_argument("--extracted-dir", default=None, help="Optional pre-extracted directory from fsck.erofs")
    ap.add_argument("--compress", default="lz4hc,9", help="mkfs.erofs -z compressor (default: lz4hc,9)")
    ap.add_argument("--no-verify", action="store_true", help="Skip fsck.erofs / dump.erofs verification")
    args = ap.parse_args()

    with open(args.config, "r", encoding="utf-8") as fp:
        cfg = json.load(fp)
    if args.partition not in cfg["partitions"]:
        sys.exit(f"Partition '{args.partition}' not found in {args.config}")

    overlay_base = os.path.dirname(os.path.abspath(args.config))
    res = repack_partition(
        src_erofs=args.src,
        out_erofs=args.out,
        part_cfg=cfg["partitions"][args.partition],
        overlay_base_dir=overlay_base,
        compress=args.compress,
        verify=not args.no_verify,
        pre_extracted_dir=args.extracted_dir,
    )
    print(json.dumps(res, indent=2))


if __name__ == "__main__":
    main()
