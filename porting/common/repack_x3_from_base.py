#!/usr/bin/env python3
"""
Extract base system/system_ext/product images from an Odin AP tar(.md5) or DSU
archive, losslessly overlay updated files onto a mounted EROFS system.img while
preserving all UID/GID/mode/symlinks/security.selinux/security.capability xattrs,
and repack with mkfs.erofs >= 1.8.9 (--tar=f -zlz4hc,9 -T0).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ext4_to_erofs_preadapt import write_pax_entry

LP_METADATA_GEOMETRY_MAGIC = 0x616C4467
LP_METADATA_GEOMETRY_SIZE = 4096
LP_METADATA_HEADER_MAGIC = 0x414C5030
LP_TARGET_TYPE_LINEAR = 0
LP_TARGET_TYPE_ZERO = 1
LP_SECTOR_SIZE = 512
SPARSE_MAGIC = 0xED26FF3A
EROFS_SUPER_MAGIC = 0xE0F5E1E2


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def is_sparse_image(path: str) -> bool:
    with open(path, "rb") as f:
        hdr = f.read(4)
    return len(hdr) == 4 and struct.unpack("<I", hdr)[0] == SPARSE_MAGIC


def is_erofs_image(path: str) -> bool:
    with open(path, "rb") as f:
        f.seek(1024)
        hdr = f.read(4)
    return len(hdr) == 4 and struct.unpack("<I", hdr)[0] == EROFS_SUPER_MAGIC


def lpunpack_super(super_raw_path: str, out_dir: str, want_parts: Tuple[str, ...] = ("system", "system_ext", "product")) -> Dict[str, str]:
    """Pure-Python Android liblp super.img unpacker (supports v10.0 - v10.2)."""
    os.makedirs(out_dir, exist_ok=True)
    with open(super_raw_path, "rb") as fp:
        fp.seek(LP_METADATA_GEOMETRY_SIZE)
        geom = fp.read(64)
        g_magic, g_struct_size = struct.unpack_from("<II", geom, 0)
        if g_magic != LP_METADATA_GEOMETRY_MAGIC:
            # Backup geometry sits at offset 8192
            fp.seek(LP_METADATA_GEOMETRY_SIZE * 2)
            geom = fp.read(64)
            g_magic, g_struct_size = struct.unpack_from("<II", geom, 0)
        if g_magic != LP_METADATA_GEOMETRY_MAGIC:
            raise RuntimeError(f"Invalid LpMetadataGeometry magic: {hex(g_magic)}")
        metadata_max_size, metadata_slot_count, _lba_align = struct.unpack_from("<III", geom, 40)

        # Primary metadata starts right after primary + backup geometry (2 * 4096 = 8192... wait:
        # Android liblp layout: 4096 reserved + 4096 primary geom + 4096 backup geom = 12288)
        meta_off = LP_METADATA_GEOMETRY_SIZE * 3
        fp.seek(meta_off)
        hdr = fp.read(256)
        m_magic, maj, min_v, hdr_size = struct.unpack_from("<IHHI", hdr, 0)
        if m_magic != LP_METADATA_HEADER_MAGIC:
            raise RuntimeError(f"Invalid LpMetadataHeader magic at {meta_off}: {hex(m_magic)}")
        tables_size = struct.unpack_from("<I", hdr, 44)[0]
        # Table descriptors start at offset 80 in LpMetadataHeader:
        # partitions(12B), extents(12B), groups(12B), block_devices(12B)
        p_off, p_num, p_esz = struct.unpack_from("<III", hdr, 80)
        e_off, e_num, e_esz = struct.unpack_from("<III", hdr, 92)

        fp.seek(meta_off + hdr_size)
        tables = fp.read(tables_size)

        extents = []
        for i in range(e_num):
            base = e_off + i * e_esz
            num_sectors, target_type, target_data, target_source = struct.unpack_from("<QIQI", tables, base)
            extents.append((num_sectors, target_type, target_data, target_source))

        found: Dict[str, Tuple[str, int, int]] = {}
        all_names: List[str] = []
        for i in range(p_num):
            base = p_off + i * p_esz
            name = tables[base : base + 36].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
            _attrs, first_ext, num_exts, _grp = struct.unpack_from("<IIII", tables, base + 36)
            all_names.append(f"{name}(exts={num_exts})")
            if num_exts == 0:
                continue
            for want in want_parts:
                if name == want or name == f"{want}_a" or name == f"{want}_b":
                    # Prefer exact name or _a over _b
                    if want not in found or name == want or (name.endswith("_a") and not found[want][0].endswith("_a")):
                        found[want] = (name, first_ext, num_exts)

        print(f"[lpunpack] LpMetadata v{maj}.{min_v}, partitions: {', '.join(all_names)}")
        extracted: Dict[str, str] = {}
        for want in want_parts:
            if want not in found:
                raise RuntimeError(f"Partition '{want}' not found in super.img (have: {all_names})")
            pname, first_ext, num_exts = found[want]
            out_path = os.path.join(out_dir, f"{want}.img")
            total_bytes = 0
            with open(out_path, "wb") as out_f:
                for ei in range(first_ext, first_ext + num_exts):
                    num_sectors, target_type, target_data, _src = extents[ei]
                    nbytes = num_sectors * LP_SECTOR_SIZE
                    total_bytes += nbytes
                    if target_type == LP_TARGET_TYPE_LINEAR:
                        fp.seek(target_data * LP_SECTOR_SIZE)
                        rem = nbytes
                        while rem > 0:
                            chunk = fp.read(min(rem, 4 * 1024 * 1024))
                            if not chunk:
                                raise RuntimeError(f"Unexpected EOF reading {pname} at extent {ei}")
                            out_f.write(chunk)
                            rem -= len(chunk)
                    elif target_type == LP_TARGET_TYPE_ZERO:
                        rem = nbytes
                        zbuf = b"\x00" * min(4 * 1024 * 1024, rem)
                        while rem > 0:
                            take = min(rem, len(zbuf))
                            out_f.write(zbuf[:take])
                            rem -= take
                    else:
                        raise RuntimeError(f"Unsupported extent target_type={target_type} in {pname}")
            print(f"[lpunpack] Extracted {pname} -> {out_path} ({total_bytes} B, erofs={is_erofs_image(out_path)})")
            extracted[want] = out_path
        return extracted


def extract_base_images(archive_path: str, out_dir: str, work_dir: str) -> Dict[str, str]:
    """Extract system.img, system_ext.img, product.img from Odin tar(.md5) or zip."""
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(work_dir, exist_ok=True)

    # Case 1: ZIP archive with direct .img files
    if zipfile.is_zipfile(archive_path):
        with zipfile.ZipFile(archive_path, "r") as zf:
            names = zf.namelist()
            found: Dict[str, str] = {}
            for want in ("system", "system_ext", "product"):
                matches = [n for n in names if os.path.basename(n) == f"{want}.img"]
                if matches:
                    dst = os.path.join(out_dir, f"{want}.img")
                    with zf.open(matches[0]) as src_f, open(dst, "wb") as dst_f:
                        shutil.copyfileobj(src_f, dst_f, length=4 * 1024 * 1024)
                    found[want] = dst
            if len(found) == 3:
                return found
            raise RuntimeError(f"ZIP archive missing required images; found {list(found.keys())}")

    # Case 2: Odin .tar / .tar.md5
    with tarfile.open(archive_path, "r:*") as tf:
        members = tf.getmembers()
        mnames = [m.name for m in members]
        print(f"[extract] Tar members: {mnames}")
        super_member = None
        direct_imgs: Dict[str, tarfile.TarInfo] = {}
        for m in members:
            bn = os.path.basename(m.name)
            if bn in ("super.img", "super.img.lz4"):
                super_member = m
            elif bn in ("system.img", "system_ext.img", "product.img"):
                direct_imgs[bn[:-4]] = m

        if len(direct_imgs) == 3:
            res: Dict[str, str] = {}
            for want, m in direct_imgs.items():
                dst = os.path.join(out_dir, f"{want}.img")
                src_f = tf.extractfile(m)
                assert src_f is not None
                with open(dst, "wb") as dst_f:
                    shutil.copyfileobj(src_f, dst_f, length=4 * 1024 * 1024)
                res[want] = dst
            return res

        if super_member is None:
            raise RuntimeError(f"No super.img(.lz4) or direct system/system_ext/product images in {archive_path}")

        bn = os.path.basename(super_member.name)
        extracted_super = os.path.join(work_dir, bn)
        print(f"[extract] Extracting {bn} ({super_member.size} B)...")
        src_f = tf.extractfile(super_member)
        assert src_f is not None
        with open(extracted_super, "wb") as dst_f:
            shutil.copyfileobj(src_f, dst_f, length=4 * 1024 * 1024)

    super_img = extracted_super
    if extracted_super.endswith(".lz4"):
        super_img = os.path.join(work_dir, "super.img")
        print(f"[extract] Decompressing {extracted_super} -> {super_img}...")
        subprocess.run(["lz4", "-d", "-f", extracted_super, super_img], check=True)
        os.remove(extracted_super)

    if is_sparse_image(super_img):
        raw_super = os.path.join(work_dir, "super.raw.img")
        print(f"[extract] Converting Android sparse super.img -> raw {raw_super}...")
        subprocess.run(["simg2img", super_img, raw_super], check=True)
        os.remove(super_img)
        super_img = raw_super

    res = lpunpack_super(super_img, out_dir)
    os.remove(super_img)
    return res


def read_xattrs(path: str) -> Dict[bytes, bytes]:
    xattrs: Dict[bytes, bytes] = {}
    for name in os.listxattr(path, follow_symlinks=False):
        try:
            val = os.getxattr(path, name, follow_symlinks=False)
        except OSError:
            continue
        xattrs[name.encode("utf-8")] = val
    return xattrs


def repack_mounted_erofs(
    mount_dir: str,
    out_erofs: str,
    overlays: List[dict],
    vol_label: str = "system",
    compress: str = "lz4hc,9",
) -> dict:
    """Walk a read-only mounted EROFS directory, apply file overlays, and pack via mkfs.erofs --tar=f."""
    overlay_map: Dict[str, dict] = {}
    for ov in overlays:
        rel = ov["path"].strip("/")
        overlay_map[rel] = ov

    stats = {
        "dirs_written": 0,
        "files_written": 0,
        "symlinks_written": 0,
        "selinux_xattrs": 0,
        "cap_xattrs": 0,
        "replaced_files": [],
        "added_files": [],
    }

    with tempfile.NamedTemporaryFile(prefix="erofs_repack_", suffix=".tar", delete=False) as tf:
        tar_path = tf.name

    seen_overlays = set()
    try:
        with open(tar_path, "wb") as out_fp:
            root_st = os.lstat(mount_dir)
            root_xattrs = read_xattrs(mount_dir)
            if b"security.selinux" not in root_xattrs:
                raise RuntimeError(
                    f"Mounted EROFS root {mount_dir} returned NO security.selinux xattr! "
                    "Ensure mount_dir is a real EROFS mount and process has CAP_SYS_ADMIN/root."
                )
            stats["selinux_xattrs"] += 1
            write_pax_entry(
                out_fp,
                "./",
                mode=root_st.st_mode,
                uid=root_st.st_uid,
                gid=root_st.st_gid,
                typeflag=b"5",
                xattrs=root_xattrs,
                mtime=0,
            )

            def walk(cur_abs: str, rel_prefix: str) -> None:
                names = sorted(os.listdir(cur_abs))
                for name in names:
                    if rel_prefix == "" and name == "lost+found":
                        continue
                    rel = f"{rel_prefix}/{name}" if rel_prefix else name
                    full = os.path.join(cur_abs, name)
                    if rel in overlay_map:
                        seen_overlays.add(rel)
                        ov = overlay_map[rel]
                        data = open(ov["source"], "rb").read()
                        mode = int(str(ov["mode"]), 8) if isinstance(ov["mode"], str) else int(ov["mode"])
                        xattrs = {b"security.selinux": ov["selinux"].encode("utf-8")}
                        write_pax_entry(
                            out_fp,
                            rel,
                            mode=mode,
                            uid=int(ov.get("uid", 0)),
                            gid=int(ov.get("gid", 0)),
                            typeflag=b"0",
                            data=data,
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["replaced_files"].append(rel)
                        stats["files_written"] += 1
                        stats["selinux_xattrs"] += 1
                        continue

                    st = os.lstat(full)
                    xattrs = read_xattrs(full)
                    if b"security.selinux" in xattrs:
                        stats["selinux_xattrs"] += 1
                    if b"security.capability" in xattrs:
                        stats["cap_xattrs"] += 1

                    if stat.S_ISDIR(st.st_mode):
                        write_pax_entry(
                            out_fp,
                            rel + "/",
                            mode=st.st_mode,
                            uid=st.st_uid,
                            gid=st.st_gid,
                            typeflag=b"5",
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["dirs_written"] += 1
                        walk(full, rel)
                    elif stat.S_ISLNK(st.st_mode):
                        target = os.readlink(full)
                        write_pax_entry(
                            out_fp,
                            rel,
                            mode=st.st_mode,
                            uid=st.st_uid,
                            gid=st.st_gid,
                            typeflag=b"2",
                            linkname=target,
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["symlinks_written"] += 1
                    elif stat.S_ISREG(st.st_mode):
                        with open(full, "rb") as rf:
                            data = rf.read()
                        write_pax_entry(
                            out_fp,
                            rel,
                            mode=st.st_mode,
                            uid=st.st_uid,
                            gid=st.st_gid,
                            typeflag=b"0",
                            data=data,
                            xattrs=xattrs,
                            mtime=0,
                        )
                        stats["files_written"] += 1
                    else:
                        raise RuntimeError(f"Unsupported file type mode={oct(st.st_mode)} at {rel}")

            walk(mount_dir, "")

            # Append any brand-new overlay files not present in the base image
            for rel, ov in sorted(overlay_map.items()):
                if rel in seen_overlays:
                    continue
                data = open(ov["source"], "rb").read()
                mode = int(str(ov["mode"]), 8) if isinstance(ov["mode"], str) else int(ov["mode"])
                xattrs = {b"security.selinux": ov["selinux"].encode("utf-8")}
                write_pax_entry(
                    out_fp,
                    rel,
                    mode=mode,
                    uid=int(ov.get("uid", 0)),
                    gid=int(ov.get("gid", 0)),
                    typeflag=b"0",
                    data=data,
                    xattrs=xattrs,
                    mtime=0,
                )
                stats["added_files"].append(rel)
                stats["files_written"] += 1
                stats["selinux_xattrs"] += 1

            out_fp.write(b"\x00" * 1024)

        if stats["selinux_xattrs"] < 500:
            raise RuntimeError(
                f"Sanity check failed: only {stats['selinux_xattrs']} security.selinux xattrs preserved!"
            )

        os.makedirs(os.path.dirname(os.path.abspath(out_erofs)), exist_ok=True)
        cmd = ["mkfs.erofs", "--tar=f", f"-z{compress}", "-T0", "--quiet"]
        if vol_label:
            cmd.extend(["-L", vol_label[:16]])
        cmd.extend([out_erofs, tar_path])
        subprocess.run(cmd, check=True)

        stats["output_bytes"] = os.path.getsize(out_erofs)
        subprocess.run(["fsck.erofs", "--extract", out_erofs], check=True, stdout=subprocess.DEVNULL)
        for rel in sorted(overlay_map.keys()):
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
    ap = argparse.ArgumentParser(description="Extract base X3 images and repack EROFS system.img with overlays")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ext = sub.add_parser("extract", help="Extract system/system_ext/product from Odin tar(.md5) or zip")
    p_ext.add_argument("--archive", required=True)
    p_ext.add_argument("--out-dir", required=True)
    p_ext.add_argument("--work-dir", required=True)

    p_rep = sub.add_parser("repack", help="Repack mounted EROFS directory with JSON overlay list")
    p_rep.add_argument("--mount-dir", required=True)
    p_rep.add_argument("--out", required=True)
    p_rep.add_argument("--overlays-json", required=True)
    p_rep.add_argument("--label", default="system")
    p_rep.add_argument("--compress", default="lz4hc,9")

    args = ap.parse_args()
    if args.cmd == "extract":
        res = extract_base_images(args.archive, args.out_dir, args.work_dir)
        print(json.dumps(res, indent=2))
    elif args.cmd == "repack":
        overlays = json.load(open(args.overlays_json, "r", encoding="utf-8"))
        res = repack_mounted_erofs(
            mount_dir=args.mount_dir,
            out_erofs=args.out,
            overlays=overlays,
            vol_label=args.label,
            compress=args.compress,
        )
        print(json.dumps(res, indent=2))


if __name__ == "__main__":
    main()
