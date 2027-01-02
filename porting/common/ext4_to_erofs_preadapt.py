#!/usr/bin/env python3
"""
Lossless Android ext4 -> EROFS pre-adaptation builder (no root required).

Reads an Android raw ext4 partition image directly at the filesystem structure
level (superblock, group descriptors, inodes, extent trees, symlinks, inline
ibody xattrs + external i_file_acl xattr blocks), applies declarative
pre-adaptation patches (deletions, root mount-point additions, file overlays,
build.prop key removals/overrides), streams a strict POSIX PAX tar archive with
exact UID/GID/mode/symlinks and raw binary SCHILY.xattr.* records (preserving
both security.selinux and binary security.capability), and packs a Linux 6.1
compatible LZ4HC EROFS image via `mkfs.erofs --tar=f -zlz4hc,9`.
"""

from __future__ import annotations

import argparse
import io
import json
import os
import stat
import struct
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Set, Tuple

EXT4_SUPER_MAGIC = 0xEF53
EXT4_EXTENTS_FL = 0x80000
EXT4_EXT_MAGIC = 0xF30A
EXT4_XATTR_MAGIC = 0xEA020000
EXT4_FEATURE_INCOMPAT_64BIT = 0x80

XATTR_PREFIXES = {
    1: b"user.",
    2: b"system.posix_acl_access",
    3: b"system.posix_acl_default",
    4: b"trusted.",
    6: b"security.",
    7: b"system.",
    8: b"system.richacl",
}


class Ext4Image:
    def __init__(self, path: str) -> None:
        self.path = path
        self.fp = open(path, "rb")
        self.fp.seek(1024)
        sb = self.fp.read(1024)
        (
            self.inodes_count,
            blocks_lo,
            _,
            _,
            _,
            self.first_data_block,
            log_block_size,
            _,
            self.blocks_per_group,
            _,
            self.inodes_per_group,
        ) = struct.unpack_from("<11I", sb, 0)
        magic = struct.unpack_from("<H", sb, 56)[0]
        if magic != EXT4_SUPER_MAGIC:
            raise ValueError(f"{path}: not an ext2/3/4 image (magic={hex(magic)})")

        self.block_size = 1024 << log_block_size
        self.inode_size = struct.unpack_from("<H", sb, 88)[0] or 128
        self.feature_incompat = struct.unpack_from("<I", sb, 96)[0]
        self.is_64bit = bool(self.feature_incompat & EXT4_FEATURE_INCOMPAT_64BIT)
        desc_size = struct.unpack_from("<H", sb, 254)[0] if self.is_64bit else 32
        self.desc_size = desc_size if desc_size >= 32 else 32
        blocks_hi = struct.unpack_from("<I", sb, 336)[0] if self.is_64bit else 0
        self.blocks_count = blocks_lo | (blocks_hi << 32)
        vol_raw = sb[120:136].split(b"\x00", 1)[0]
        self.volume_name = vol_raw.decode("utf-8", errors="ignore")

        self.num_groups = (self.inodes_count + self.inodes_per_group - 1) // self.inodes_per_group
        gdt_offset = (self.first_data_block + 1) * self.block_size
        self.fp.seek(gdt_offset)
        gdt = self.fp.read(self.num_groups * self.desc_size)
        self.inode_tables: List[int] = []
        for g in range(self.num_groups):
            off = g * self.desc_size
            lo = struct.unpack_from("<I", gdt, off + 8)[0]
            hi = struct.unpack_from("<I", gdt, off + 40)[0] if self.desc_size >= 64 else 0
            self.inode_tables.append(lo | (hi << 32))

    def close(self) -> None:
        self.fp.close()

    def read_block(self, blk: int) -> bytes:
        self.fp.seek(blk * self.block_size)
        return self.fp.read(self.block_size)

    def read_inode(self, ino: int) -> dict:
        if ino < 1 or ino > self.inodes_count:
            raise ValueError(f"Invalid inode {ino}")
        grp = (ino - 1) // self.inodes_per_group
        idx = (ino - 1) % self.inodes_per_group
        off = self.inode_tables[grp] * self.block_size + idx * self.inode_size
        self.fp.seek(off)
        raw = self.fp.read(self.inode_size)

        mode, uid_lo, size_lo, atime, ctime, mtime, dtime, gid_lo, links_count, blocks_lo, flags = (
            struct.unpack_from("<HHIIIIIHHII", raw, 0)
        )
        i_block = raw[40:100]
        file_acl_lo = struct.unpack_from("<I", raw, 104)[0]
        size_hi = struct.unpack_from("<I", raw, 108)[0]
        uid_hi, gid_hi = struct.unpack_from("<HH", raw, 120)
        file_acl_hi = struct.unpack_from("<H", raw, 118)[0]

        uid = uid_lo | (uid_hi << 16)
        gid = gid_lo | (gid_hi << 16)
        size = size_lo | ((size_hi << 32) if stat.S_ISREG(mode) else 0)
        file_acl = file_acl_lo | (file_acl_hi << 32)

        xattrs: Dict[bytes, bytes] = {}
        if self.inode_size > 128:
            extra_isize = struct.unpack_from("<H", raw, 128)[0]
            ibody_off = 128 + extra_isize
            if ibody_off + 4 <= self.inode_size:
                if struct.unpack_from("<I", raw, ibody_off)[0] == EXT4_XATTR_MAGIC:
                    self._parse_xattrs(raw[ibody_off + 4 :], 0, xattrs)
        if file_acl:
            blk = self.read_block(file_acl)
            if struct.unpack_from("<I", blk, 0)[0] == EXT4_XATTR_MAGIC:
                self._parse_xattrs(blk, 32, xattrs, value_base=0)

        return {
            "ino": ino,
            "mode": mode,
            "uid": uid,
            "gid": gid,
            "size": size,
            "mtime": mtime,
            "links": links_count,
            "blocks": blocks_lo,
            "flags": flags,
            "i_block": i_block,
            "xattrs": xattrs,
        }

    def _parse_xattrs(
        self, buf: bytes, start_off: int, out: Dict[bytes, bytes], value_base: Optional[int] = None
    ) -> None:
        if value_base is None:
            value_base = start_off
        pos = start_off
        blen = len(buf)
        while pos + 16 <= blen:
            name_len, name_idx, val_offs, val_inum, val_size = struct.unpack_from("<BBHII", buf, pos)
            if name_len == 0 and name_idx == 0 and val_offs == 0 and val_inum == 0:
                break
            name_bytes = buf[pos + 16 : pos + 16 + name_len]
            prefix = XATTR_PREFIXES.get(name_idx)
            if prefix is not None and val_inum == 0:
                full_name = prefix + name_bytes
                vstart = value_base + val_offs
                val = buf[vstart : vstart + val_size]
                if full_name == b"security.selinux":
                    val = val.rstrip(b"\x00")
                out[full_name] = val
            entry_len = (16 + name_len + 3) & ~3
            pos += entry_len

    def _collect_extents(self, node_bytes: bytes, extents: List[Tuple[int, int, int, bool]]) -> None:
        magic, entries, _max_e, depth, _gen = struct.unpack_from("<HHHHI", node_bytes, 0)
        if magic != EXT4_EXT_MAGIC:
            raise ValueError(f"Bad ext4 extent magic: {hex(magic)}")
        if depth == 0:
            for i in range(entries):
                off = 12 + i * 12
                ee_block, ee_len, ee_start_hi, ee_start_lo = struct.unpack_from("<IHHI", node_bytes, off)
                uninit = ee_len > 32768
                real_len = ee_len - 32768 if uninit else ee_len
                phys = ee_start_lo | (ee_start_hi << 32)
                extents.append((ee_block, real_len, phys, uninit))
        else:
            for i in range(entries):
                off = 12 + i * 12
                _ei_block, ei_leaf_lo, ei_leaf_hi, _unused = struct.unpack_from("<IIHH", node_bytes, off)
                leaf_blk = ei_leaf_lo | (ei_leaf_hi << 32)
                child = self.read_block(leaf_blk)
                self._collect_extents(child, extents)

    def read_data(self, inode: dict) -> bytes:
        size = inode["size"]
        if size == 0:
            return b""
        if stat.S_ISLNK(inode["mode"]) and size <= 60 and inode["blocks"] == 0:
            return inode["i_block"][:size]

        out = bytearray(size)
        bs = self.block_size
        if inode["flags"] & EXT4_EXTENTS_FL:
            extents: List[Tuple[int, int, int, bool]] = []
            self._collect_extents(inode["i_block"], extents)
            for lblk, length, phys, uninit in extents:
                if uninit or phys == 0:
                    continue
                byte_off = lblk * bs
                if byte_off >= size:
                    continue
                to_read = min(length * bs, size - byte_off)
                self.fp.seek(phys * bs)
                chunk = self.fp.read(to_read)
                out[byte_off : byte_off + len(chunk)] = chunk
        else:
            # Classic direct + indirect pointers fallback
            ptrs = list(struct.unpack_from("<15I", inode["i_block"], 0))
            blocks: List[int] = []
            blocks.extend(ptrs[:12])
            per_blk = bs // 4
            if ptrs[12]:
                b1 = self.read_block(ptrs[12])
                blocks.extend(struct.unpack_from(f"<{per_blk}I", b1, 0))
            if ptrs[13]:
                b2 = self.read_block(ptrs[13])
                for p1 in struct.unpack_from(f"<{per_blk}I", b2, 0):
                    if p1:
                        b1 = self.read_block(p1)
                        blocks.extend(struct.unpack_from(f"<{per_blk}I", b1, 0))
                    else:
                        blocks.extend([0] * per_blk)
            for idx, phys in enumerate(blocks):
                byte_off = idx * bs
                if byte_off >= size:
                    break
                if phys == 0:
                    continue
                to_read = min(bs, size - byte_off)
                self.fp.seek(phys * bs)
                chunk = self.fp.read(to_read)
                out[byte_off : byte_off + len(chunk)] = chunk
        return bytes(out)

    def iter_dir(self, inode: dict) -> List[Tuple[str, int, int]]:
        data = self.read_data(inode)
        res: List[Tuple[str, int, int]] = []
        pos = 0
        dlen = len(data)
        while pos + 8 <= dlen:
            ino, rec_len, name_len, ftype = struct.unpack_from("<IHBB", data, pos)
            if rec_len < 8:
                break
            if ino != 0 and name_len > 0:
                name = data[pos + 8 : pos + 8 + name_len].decode("utf-8", errors="surrogateescape")
                if name not in (".", ".."):
                    res.append((name, ino, ftype))
            pos += rec_len
        return res


# ---- Raw POSIX PAX tar writer (supports binary SCHILY.xattr.* & long paths) ----

def _pax_record(key: bytes, val: bytes) -> bytes:
    body = b" " + key + b"=" + val + b"\n"
    n = len(body) + 1
    while True:
        s = str(n).encode("ascii")
        if len(s) + len(body) == n:
            return s + body
        n = len(s) + len(body)


def _pad512(data: bytes) -> bytes:
    rem = len(data) % 512
    return data + (b"\x00" * (512 - rem) if rem else b"")


def _ustar_header(
    name: bytes,
    mode: int,
    uid: int,
    gid: int,
    size: int,
    mtime: int,
    typeflag: bytes,
    linkname: bytes = b"",
) -> bytes:
    h = bytearray(512)
    h[0 : min(len(name), 100)] = name[:100]
    h[100:108] = f"{mode & 0o7777:07o}\0".encode("ascii")
    h[108:116] = f"{uid & 0o7777777:07o}\0".encode("ascii")
    h[116:124] = f"{gid & 0o7777777:07o}\0".encode("ascii")
    h[124:136] = f"{size:011o}\0".encode("ascii") if size < (1 << 33) else b"00000000000\0"
    h[136:148] = f"{mtime & 0o77777777777:011o}\0".encode("ascii")
    h[148:156] = b"        "
    h[156:157] = typeflag
    h[157 : 157 + min(len(linkname), 100)] = linkname[:100]
    h[257:263] = b"ustar\0"
    h[263:265] = b"00"
    chk = sum(h)
    h[148:156] = f"{chk:06o}\0 ".encode("ascii")
    return bytes(h)


def write_pax_entry(
    out_fp,
    rel_path: str,
    mode: int,
    uid: int,
    gid: int,
    typeflag: bytes,
    data: bytes = b"",
    linkname: str = "",
    xattrs: Optional[Dict[bytes, bytes]] = None,
    mtime: int = 0,
) -> None:
    path_b = rel_path.encode("utf-8", errors="surrogateescape")
    link_b = linkname.encode("utf-8", errors="surrogateescape")
    pax_parts: List[bytes] = []
    if len(path_b) > 99 or any(b >= 0x80 for b in path_b):
        pax_parts.append(_pax_record(b"path", path_b))
    if link_b and (len(link_b) > 99 or any(b >= 0x80 for b in link_b)):
        pax_parts.append(_pax_record(b"linkpath", link_b))
    if len(data) >= (1 << 33):
        pax_parts.append(_pax_record(b"size", str(len(data)).encode("ascii")))
    if xattrs:
        for k, v in sorted(xattrs.items()):
            pax_parts.append(_pax_record(b"SCHILY.xattr." + k, v))

    if pax_parts:
        pax_blob = b"".join(pax_parts)
        pax_name = b"PaxHeaders/" + path_b[-80:]
        out_fp.write(_ustar_header(pax_name, 0o644, 0, 0, len(pax_blob), 0, b"x"))
        out_fp.write(_pad512(pax_blob))

    out_fp.write(_ustar_header(path_b, mode, uid, gid, len(data), mtime, typeflag, link_b))
    if data:
        out_fp.write(_pad512(data))


def patch_build_prop(raw: bytes, patch_cfg: dict) -> bytes:
    lines = raw.decode("utf-8", errors="replace").splitlines()
    remove_exact: Set[str] = set(patch_cfg.get("remove_keys", []))
    remove_prefixes: List[str] = list(patch_cfg.get("remove_prefixes", []))
    set_keys: Dict[str, str] = dict(patch_cfg.get("set_keys", {}))

    out_lines: List[str] = []
    seen_set: Set[str] = set()
    for line in lines:
        s = line.strip()
        if s and not s.startswith("#") and "=" in s:
            k = s.split("=", 1)[0].strip()
            if k in remove_exact or any(k.startswith(p) for p in remove_prefixes):
                continue
            if k in set_keys:
                if k not in seen_set:
                    out_lines.append(f"{k}={set_keys[k]}")
                    seen_set.add(k)
                continue
        out_lines.append(line)

    added = [f"{k}={v}" for k, v in set_keys.items() if k not in seen_set]
    if added:
        out_lines.append("")
        out_lines.append("# --- SM-L705F DSU Pre-Adaptation Overrides ---")
        out_lines.extend(added)

    return ("\n".join(out_lines) + "\n").encode("utf-8")


def is_deleted(rel_path: str, delete_set: Set[str], delete_prefixes: Tuple[str, ...]) -> bool:
    return rel_path in delete_set or rel_path.startswith(delete_prefixes)


def verify_erofs_linux61_symlinks(erofs_path: str) -> List[Tuple[int, str, int, int, int, int, int]]:
    """Return any FLAT_INLINE symlinks whose (inode_blk_off + hdr + xattr + size) > blksz.

    Linux <= 6.1 (including SM-L705F 6.1.134) erofs_fill_symlink() requires an inline
    symlink's inode header, xattrs, and inline target string to fit inside a single
    block; otherwise readlink fails with -EFSCORRUPTED ("inline data cross block boundary").
    """
    bad: List[Tuple[int, str, int, int, int, int, int]] = []
    with open(erofs_path, "rb") as f:
        f.seek(1024)
        sb = f.read(128)
        magic, _csum, _feat, blkszbits, _ext, root_nid = struct.unpack_from("<IIIBBH", sb, 0)
        if magic != 0xE0F5E1E2:
            raise RuntimeError(f"Not an EROFS image: {erofs_path} (magic=0x{magic:x})")
        _inos, _bt, _btn, _blocks, meta_blkaddr, _xattr_blkaddr = struct.unpack_from("<QQIIII", sb, 16)
        blksz = 1 << blkszbits
        meta_off = meta_blkaddr * blksz

        def read_inode(nid: int):
            off = meta_off + nid * 32
            f.seek(off)
            raw = f.read(64)
            fmt = struct.unpack_from("<H", raw, 0)[0]
            ver = fmt & 1
            dl = (fmt >> 1) & 7
            if ver == 0:
                _f, xic, mode, _nl, sz, _res, iu = struct.unpack_from("<HHHHIII", raw, 0)
                hdr = 32
            else:
                _f, xic, mode, _res, sz, iu = struct.unpack_from("<HHHHQI", raw, 0)
                hdr = 64
            xsz = 0 if xic == 0 else (xic - 1) * 4 + 12
            return off, hdr, xsz, dl, mode, sz, iu

        visited: Set[int] = set()
        stack: List[Tuple[int, str]] = [(root_nid, "/")]
        while stack:
            nid, path = stack.pop()
            if nid in visited:
                continue
            visited.add(nid)
            off, hdr, xsz, dl, mode, sz, iu = read_inode(nid)
            ftype = mode & 0o170000
            if ftype == 0o120000 and dl == 2:  # S_IFLNK + EROFS_INODE_FLAT_INLINE
                inode_blk_off = off % blksz
                if inode_blk_off + hdr + xsz + sz > blksz:
                    bad.append((nid, path, inode_blk_off, hdr, xsz, sz, blksz))
            elif ftype == 0o040000 and dl in (0, 2):  # S_IFDIR
                nblocks = sz // blksz
                tail = sz % blksz
                chunks = []
                for bi in range(nblocks):
                    f.seek((iu + bi) * blksz)
                    chunks.append(f.read(blksz))
                if tail:
                    f.seek(off + hdr + xsz if dl == 2 else (iu + nblocks) * blksz)
                    chunks.append(f.read(tail))
                for blk in chunks:
                    if len(blk) < 12:
                        continue
                    fno = struct.unpack_from("<H", blk, 8)[0]
                    if fno < 12 or fno > len(blk):
                        continue
                    ndirents = fno // 12
                    for di in range(ndirents):
                        d_nid, d_nameoff, _d_ft = struct.unpack_from("<QHB", blk, di * 12)
                        next_off = (
                            struct.unpack_from("<H", blk, (di + 1) * 12 + 8)[0]
                            if di + 1 < ndirents
                            else len(blk)
                        )
                        name = blk[d_nameoff:next_off].split(b"\x00", 1)[0].decode("utf-8", "replace")
                        if name not in ("", ".", ".."):
                            stack.append((d_nid, path.rstrip("/") + "/" + name))
    return bad


def build_partition(
    src_ext4: str,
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
    add_symlinks: List[dict] = part_cfg.get("add_symlinks", [])
    merge_ext4_list: List[dict] = part_cfg.get("merge_ext4", [])
    replace_files_set = {f["path"].strip("/") for f in add_files}
    replace_dirs_set = {d["path"].strip("/") for d in add_dirs}
    replace_symlinks_set = {s["path"].strip("/") for s in add_symlinks}
    vol_label = part_cfg.get("label", "")

    img = Ext4Image(src_ext4)
    stats = {
        "source_ext4": src_ext4,
        "output_erofs": out_erofs,
        "dirs_written": 0,
        "files_written": 0,
        "symlinks_written": 0,
        "deleted_count": 0,
        "merged_entries": 0,
        "patched_props": [],
        "added_dirs": [],
        "added_files": [],
        "added_symlinks": [],
        "capabilities_preserved": 0,
    }
    emitted_paths: Set[str] = set()

    with tempfile.NamedTemporaryFile(prefix="erofs_pax_", suffix=".tar", delete=False) as tf:
        tar_path = tf.name

    try:
        with open(tar_path, "wb") as out_fp:
            # 1. Emit root "." directory with exact original root inode attributes & SELinux label
            root_ino = img.read_inode(2)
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

            # 2. Traverse ext4 tree deterministically
            def walk(
                src_img: Ext4Image,
                ino_dict: dict,
                prefix: str,
                *,
                is_merge: bool = False,
            ) -> None:
                entries = sorted(src_img.iter_dir(ino_dict), key=lambda x: x[0])
                for name, child_ino_num, _ftype in entries:
                    if prefix == "" and name == "lost+found":
                        continue
                    rel = f"{prefix}/{name}" if prefix else name
                    if is_deleted(rel, delete_set, delete_prefixes):
                        stats["deleted_count"] += 1
                        continue
                    # Skip original entry if explicitly replaced by add_dirs, add_files, or add_symlinks
                    if rel in replace_dirs_set or rel in replace_files_set or rel in replace_symlinks_set:
                        stats["deleted_count"] += 1
                        continue

                    cino = src_img.read_inode(child_ino_num)
                    mode = cino["mode"]
                    xattrs = cino["xattrs"]
                    if b"security.capability" in xattrs:
                        stats["capabilities_preserved"] += 1

                    if stat.S_ISDIR(mode):
                        if rel not in emitted_paths:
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
                            emitted_paths.add(rel)
                            stats["dirs_written"] += 1
                            if is_merge:
                                stats["merged_entries"] += 1
                        walk(src_img, cino, rel, is_merge=is_merge)
                    elif stat.S_ISLNK(mode):
                        if rel in emitted_paths:
                            continue
                        target = src_img.read_data(cino).decode("utf-8", errors="surrogateescape")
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
                        emitted_paths.add(rel)
                        stats["symlinks_written"] += 1
                        if is_merge:
                            stats["merged_entries"] += 1
                    elif stat.S_ISREG(mode):
                        if rel in emitted_paths:
                            continue
                        data = src_img.read_data(cino)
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
                        emitted_paths.add(rel)
                        stats["files_written"] += 1
                        if is_merge:
                            stats["merged_entries"] += 1
                    else:
                        raise RuntimeError(f"Unsupported file type mode={oct(mode)} at {rel}")

            walk(img, root_ino, "")

            # 2b. Optional lossless merge of secondary ext4 subtrees (e.g. mi_ext, product/pangu)
            for mspec in merge_ext4_list:
                m_path = mspec["source_image"]
                if not os.path.isabs(m_path):
                    m_path = os.path.join(overlay_base_dir, m_path)
                src_prefix = mspec.get("src_prefix", "").strip("/")
                dst_prefix = mspec.get("dst_prefix", "").strip("/")
                m_img = Ext4Image(m_path)
                try:
                    cur_ino = m_img.read_inode(2)
                    if src_prefix:
                        for seg in src_prefix.split("/"):
                            found_num = None
                            for ename, eino, _eft in m_img.iter_dir(cur_ino):
                                if ename == seg:
                                    found_num = eino
                                    break
                            if found_num is None:
                                raise RuntimeError(
                                    f"merge_ext4 src_prefix '{src_prefix}' missing segment '{seg}' in {m_path}"
                                )
                            cur_ino = m_img.read_inode(found_num)
                    walk(m_img, cur_ino, dst_prefix, is_merge=True)
                finally:
                    m_img.close()

            # 3. Emit added directories (e.g. /efs, /prism, /optics, /omr, /cache)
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

            # 4. Emit added / replaced overlay files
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

            # 5. Emit added / replaced symlinks (e.g. /system/lib/modules -> /system_dlkm/lib/modules)
            for sspec in add_symlinks:
                rel = sspec["path"].strip("/")
                target = str(sspec["target"])
                mode = int(str(sspec.get("mode", "0777")), 8) if isinstance(sspec.get("mode", "0777"), str) else int(sspec["mode"])
                xattrs = {b"security.selinux": sspec["selinux"].encode("utf-8")}
                write_pax_entry(
                    out_fp,
                    rel,
                    mode=mode,
                    uid=int(sspec.get("uid", 0)),
                    gid=int(sspec.get("gid", 0)),
                    typeflag=b"2",
                    linkname=target,
                    xattrs=xattrs,
                    mtime=0,
                )
                stats["added_symlinks"].append(rel)
                stats["symlinks_written"] += 1

            # Standard tar end-of-archive 2 zero blocks
            out_fp.write(b"\x00" * 1024)

        img.close()

        os.makedirs(os.path.dirname(os.path.abspath(out_erofs)), exist_ok=True)
        cmd = ["mkfs.erofs", "--tar=f", f"-z{compress}", "-T0", "--quiet"]
        if vol_label:
            cmd.extend(["-L", vol_label[:16]])
        cmd.extend([out_erofs, tar_path])
        subprocess.run(cmd, check=True)

        stats["output_bytes"] = os.path.getsize(out_erofs)
        stats["source_bytes"] = os.path.getsize(src_ext4)

        if verify:
            subprocess.run(["fsck.erofs", "--extract", out_erofs], check=True, stdout=subprocess.DEVNULL)
            sb_out = subprocess.check_output(["dump.erofs", "-s", out_erofs], text=True)
            stats["erofs_superblock"] = sb_out.strip()
            # Verify added dirs, files, & symlinks exist in EROFS with SELinux xattrs
            for rel in stats["added_dirs"] + stats["added_files"] + stats["added_symlinks"]:
                out = subprocess.check_output(["dump.erofs", f"--path=/{rel}", out_erofs], text=True)
                if "Xattr size: 0" in out:
                    raise RuntimeError(f"Verification failed: /{rel} has 0 xattrs in {out_erofs}")
            # Verify root / has non-zero xattr
            root_out = subprocess.check_output(["dump.erofs", "--path=/", out_erofs], text=True)
            if "Xattr size: 0" in root_out:
                raise RuntimeError(f"Verification failed: root / has 0 xattrs in {out_erofs}")
            # Linux <= 6.1 erofs_fill_symlink() rejects FLAT_INLINE symlinks whose
            # (inode_blk_off + inode_isize + xattr_isize + i_size) > blksz with -EFSCORRUPTED.
            bad_symlinks = verify_erofs_linux61_symlinks(out_erofs)
            if bad_symlinks:
                sample = ", ".join(f"{p}@nid={n}(off={o}+hdr={h}+xattr={x}+sz={s}>{b})"
                                   for n, p, o, h, x, s, b in bad_symlinks[:5])
                raise RuntimeError(
                    f"Linux 6.1 EROFS symlink block-boundary violation in {out_erofs}: "
                    f"{len(bad_symlinks)} bad symlink(s): {sample}"
                )
            stats["linux61_symlink_check"] = "PASS (0 cross-block inline symlinks)"

        return stats
    finally:
        if os.path.exists(tar_path):
            os.remove(tar_path)


def main() -> None:
    ap = argparse.ArgumentParser(description="Lossless Android ext4 -> EROFS pre-adaptation builder")
    ap.add_argument("--config", required=True, help="Path to preadapt_config.json")
    ap.add_argument("--partition", required=True, help="Partition key in config (system, system_ext, product)")
    ap.add_argument("--src", required=True, help="Source raw ext4 image")
    ap.add_argument("--out", required=True, help="Output EROFS image")
    ap.add_argument("--compress", default="lz4hc,9", help="mkfs.erofs -z compressor (default: lz4hc,9)")
    ap.add_argument("--no-verify", action="store_true", help="Skip fsck.erofs / dump.erofs verification")
    args = ap.parse_args()

    cfg = json.load(open(args.config, "r", encoding="utf-8"))
    if args.partition not in cfg["partitions"]:
        sys.exit(f"Partition '{args.partition}' not found in {args.config}")

    overlay_base = os.path.dirname(os.path.abspath(args.config))
    res = build_partition(
        src_ext4=args.src,
        out_erofs=args.out,
        part_cfg=cfg["partitions"][args.partition],
        overlay_base_dir=overlay_base,
        compress=args.compress,
        verify=not args.no_verify,
    )
    print(json.dumps(res, indent=2))


if __name__ == "__main__":
    main()
