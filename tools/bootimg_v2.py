#!/usr/bin/env python3
"""
GW-Advanced Boot Image v2 & Deterministic newc CPIO Tool (SM-L705F).

Pure-Python, reproducible Boot Header v2 unpack/repack tool with direct in-memory
newc CPIO editing (preserving all original uid/gid/mode/symlink/device entries
without requiring root privileges) and LZ4-legacy ramdisk compression.
"""

import argparse
import hashlib
import json
import os
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
from collections import OrderedDict

BOOT_MAGIC = b"ANDROID!"
BOOT_V2_HEADER_SIZE = 1660
AVB_FOOTER_MAGIC = b"AVBf"
AVB_FOOTER_SIZE = 64
CPIO_NEWC_MAGIC = b"070701"
CPIO_TRAILER = "TRAILER!!!"
SM_L705F_RECOVERY_SIZE = 117440512  # 112 MiB (PIT ID 21, 229376 * 512 B)


def align_up(n: int, page: int) -> int:
    return ((n + page - 1) // page) * page


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def compute_boot_v2_id(kernel: bytes, ramdisk: bytes, second: bytes,
                       recovery_dtbo: bytes, dtb: bytes) -> bytes:
    """Compute Android Boot Header v2 SHA-1 digest (matches SM-L705F stock recovery.img)."""
    h = hashlib.sha1()
    for blob in (kernel, ramdisk, second, recovery_dtbo, dtb):
        h.update(blob)
        h.update(struct.pack("<I", len(blob)))
    return h.digest().ljust(32, b"\x00")


def parse_boot_v2_header(data: bytes) -> dict:
    if len(data) < BOOT_V2_HEADER_SIZE or data[:8] != BOOT_MAGIC:
        raise ValueError("Not an ANDROID! boot image")
    (ksize, kaddr, rsize, raddr, ssize, saddr, taddr, psize, hver, osv) = struct.unpack(
        "<10I", data[8:48]
    )
    if hver != 2:
        raise ValueError(f"Expected boot header v2, got v{hver}")
    name = data[48:64].split(b"\x00", 1)[0].decode("ascii", "replace")
    cmdline = data[64:576].split(b"\x00", 1)[0].decode("ascii", "replace")
    bid = data[576:608].hex()
    ecmd = data[608:1632].split(b"\x00", 1)[0].decode("ascii", "replace")
    (dtbo_sz, dtbo_off, hdr_sz, dtb_sz, dtb_addr) = struct.unpack("<IQIIQ", data[1632:1660])
    return {
        "header_version": hver,
        "header_size": hdr_sz,
        "page_size": psize,
        "os_version": osv,
        "name": name,
        "cmdline": cmdline,
        "extra_cmdline": ecmd,
        "id_hex": bid,
        "kernel_size": ksize,
        "kernel_addr": kaddr,
        "ramdisk_size": rsize,
        "ramdisk_addr": raddr,
        "second_size": ssize,
        "second_addr": saddr,
        "tags_addr": taddr,
        "recovery_dtbo_size": dtbo_sz,
        "recovery_dtbo_offset": dtbo_off,
        "dtb_size": dtb_sz,
        "dtb_addr": dtb_addr,
    }


def build_boot_v2_header(meta: dict, ksize: int, rsize: int, ssize: int,
                         dtbo_sz: int, dtbo_off: int, dtb_sz: int,
                         boot_id: bytes) -> bytes:
    psize = int(meta["page_size"])
    hdr = bytearray(psize)
    hdr[0:8] = BOOT_MAGIC
    struct.pack_into(
        "<10I", hdr, 8,
        ksize, int(meta["kernel_addr"]),
        rsize, int(meta["ramdisk_addr"]),
        ssize, int(meta["second_addr"]),
        int(meta["tags_addr"]), psize,
        2, int(meta["os_version"]),
    )
    name_b = meta.get("name", "").encode("ascii")[:15]
    hdr[48:48 + len(name_b)] = name_b
    cmd_b = meta.get("cmdline", "").encode("ascii")[:511]
    hdr[64:64 + len(cmd_b)] = cmd_b
    hdr[576:608] = boot_id[:32].ljust(32, b"\x00")
    ecmd_b = meta.get("extra_cmdline", "").encode("ascii")[:1023]
    hdr[608:608 + len(ecmd_b)] = ecmd_b
    struct.pack_into(
        "<IQIIQ", hdr, 1632,
        dtbo_sz, dtbo_off, int(meta.get("header_size", BOOT_V2_HEADER_SIZE)),
        dtb_sz, int(meta["dtb_addr"]),
    )
    return bytes(hdr)


def unpack_image(img_path: str, out_dir: str, decompress_ramdisk: bool = True) -> dict:
    os.makedirs(out_dir, exist_ok=True)
    data = open(img_path, "rb").read()
    meta = parse_boot_v2_header(data)
    psize = meta["page_size"]

    off = psize
    k = data[off:off + meta["kernel_size"]]; off += align_up(meta["kernel_size"], psize)
    r = data[off:off + meta["ramdisk_size"]]; off += align_up(meta["ramdisk_size"], psize)
    s = data[off:off + meta["second_size"]]; off += align_up(meta["second_size"], psize)
    dtbo_actual_off = off
    dtbo = data[off:off + meta["recovery_dtbo_size"]]; off += align_up(meta["recovery_dtbo_size"], psize)
    dtb = data[off:off + meta["dtb_size"]]; off += align_up(meta["dtb_size"], psize)
    sections_end = off

    meta["partition_size"] = len(data)
    meta["sections_end"] = sections_end
    meta["dtbo_offset_verified"] = (dtbo_actual_off == meta["recovery_dtbo_offset"])

    footer = data[-AVB_FOOTER_SIZE:]
    avb_info = None
    tail = b""
    vbmeta = b""
    if footer[:4] == AVB_FOOTER_MAGIC:
        f_maj, f_min, orig_sz, vb_off, vb_sz = struct.unpack(">IIQQQ", footer[4:36])
        avb_info = {
            "major": f_maj,
            "minor": f_min,
            "original_image_size": orig_sz,
            "vbmeta_offset": vb_off,
            "vbmeta_size": vb_sz,
        }
        if orig_sz > sections_end:
            tail = data[sections_end:orig_sz]
        vbmeta = data[vb_off:vb_off + vb_sz]
        open(os.path.join(out_dir, "avb_vbmeta.bin"), "wb").write(vbmeta)
        open(os.path.join(out_dir, "avb_footer.bin"), "wb").write(footer)
    else:
        # Check for trailing SEANDROIDENFORCE without AVB footer
        rem = data[sections_end:].rstrip(b"\x00")
        if rem:
            tail = rem

    meta["avb_footer"] = avb_info
    meta["samsung_tail_size"] = len(tail)
    meta["kernel_sha256"] = sha256_bytes(k)
    meta["ramdisk_lz4_sha256"] = sha256_bytes(r)
    meta["recovery_dtbo_sha256"] = sha256_bytes(dtbo)
    meta["dtb_sha256"] = sha256_bytes(dtb)
    meta["image_sha256"] = sha256_bytes(data)

    open(os.path.join(out_dir, "kernel"), "wb").write(k)
    open(os.path.join(out_dir, "ramdisk.lz4"), "wb").write(r)
    if s:
        open(os.path.join(out_dir, "second"), "wb").write(s)
    open(os.path.join(out_dir, "recovery_dtbo"), "wb").write(dtbo)
    open(os.path.join(out_dir, "dtb"), "wb").write(dtb)
    open(os.path.join(out_dir, "samsung_tail.bin"), "wb").write(tail)

    if decompress_ramdisk and r:
        cpio_path = os.path.join(out_dir, "ramdisk.cpio")
        subprocess.run(["lz4", "-dqf", os.path.join(out_dir, "ramdisk.lz4"), cpio_path], check=True)
        meta["ramdisk_cpio_size"] = os.path.getsize(cpio_path)
        meta["ramdisk_cpio_sha256"] = sha256_file(cpio_path)

    with open(os.path.join(out_dir, "header.json"), "w") as f:
        json.dump(meta, f, indent=2)
    return meta


# ---------------- Deterministic newc CPIO Editor ----------------

class CpioEntry:
    __slots__ = (
        "ino", "mode", "uid", "gid", "nlink", "mtime", "filesize",
        "devmajor", "devminor", "rdevmajor", "rdevminor", "name", "data"
    )

    def __init__(self, ino, mode, uid, gid, nlink, mtime, devmajor, devminor,
                 rdevmajor, rdevminor, name, data):
        self.ino = ino
        self.mode = mode
        self.uid = uid
        self.gid = gid
        self.nlink = nlink
        self.mtime = mtime
        self.filesize = len(data)
        self.devmajor = devmajor
        self.devminor = devminor
        self.rdevmajor = rdevmajor
        self.rdevminor = rdevminor
        self.name = name
        self.data = data


def read_cpio_newc(cpio_bytes: bytes) -> OrderedDict:
    entries = OrderedDict()
    pos = 0
    n = len(cpio_bytes)
    while pos + 110 <= n:
        magic = cpio_bytes[pos:pos + 6]
        if magic != CPIO_NEWC_MAGIC:
            # Some archives pad trailing NULs after TRAILER!!!
            if all(b == 0 for b in cpio_bytes[pos:]):
                break
            raise ValueError(f"Invalid CPIO magic {magic!r} at offset {pos}")
        fields = [int(cpio_bytes[pos + 6 + i * 8:pos + 14 + i * 8], 16) for i in range(13)]
        (ino, mode, uid, gid, nlink, mtime, filesize,
         devmaj, devmin, rdevmaj, rdevmin, namesize, _check) = fields
        pos += 110
        name = cpio_bytes[pos:pos + namesize - 1].decode("utf-8", "surrogateescape")
        pos = align_up(pos + namesize, 4)
        data = cpio_bytes[pos:pos + filesize]
        pos = align_up(pos + filesize, 4)
        if name == CPIO_TRAILER:
            break
        norm_name = name.lstrip("./") if name != "." else "."
        entries[norm_name] = CpioEntry(
            ino, mode, uid, gid, nlink, mtime, devmaj, devmin, rdevmaj, rdevmin,
            norm_name, data
        )
    return entries


def write_cpio_newc(entries: OrderedDict) -> bytes:
    out = bytearray()

    def emit(e: CpioEntry):
        name_b = e.name.encode("utf-8", "surrogateescape") + b"\x00"
        hdr = (
            f"070701"
            f"{e.ino:08x}{e.mode:08x}{e.uid:08x}{e.gid:08x}"
            f"{e.nlink:08x}{e.mtime:08x}{len(e.data):08x}"
            f"{e.devmajor:08x}{e.devminor:08x}{e.rdevmajor:08x}{e.rdevminor:08x}"
            f"{len(name_b):08x}{0:08x}"
        ).encode("ascii")
        out.extend(hdr)
        out.extend(name_b)
        while len(out) % 4:
            out.append(0)
        out.extend(e.data)
        while len(out) % 4:
            out.append(0)

    for e in entries.values():
        emit(e)
    emit(CpioEntry(0, 0, 0, 0, 1, 0, 0, 0, 0, 0, CPIO_TRAILER, b""))
    # Pad to 512-byte cpio block boundary
    while len(out) % 512:
        out.append(0)
    return bytes(out)


def ensure_parent_dirs(entries: OrderedDict, rel_path: str, next_ino: list):
    parts = rel_path.strip("/").split("/")[:-1]
    cur = ""
    for p in parts:
        cur = f"{cur}/{p}" if cur else p
        if cur not in entries:
            entries[cur] = CpioEntry(
                next_ino[0], stat.S_IFDIR | 0o755, 0, 0, 2, 0, 0, 0, 0, 0, cur, b""
            )
            next_ino[0] += 1


def patch_cpio(cpio_in: str, cpio_out: str, ops: list) -> dict:
    entries = read_cpio_newc(open(cpio_in, "rb").read())
    max_ino = max((e.ino for e in entries.values()), default=100)
    next_ino = [max_ino + 1]
    report = {"added": [], "replaced": [], "removed": [], "mkdir": [], "symlink": []}

    for op in ops:
        kind = op["op"]
        dst = op["dst"].lstrip("/")
        if kind == "add":
            data = open(op["src"], "rb").read()
            mode = stat.S_IFREG | int(op["mode"], 8)
            uid = int(op.get("uid", 0))
            gid = int(op.get("gid", 0))
            ensure_parent_dirs(entries, dst, next_ino)
            if dst in entries:
                old = entries[dst]
                entries[dst] = CpioEntry(old.ino, mode, uid, gid, 1, 0, 0, 0, 0, 0, dst, data)
                report["replaced"].append({"path": dst, "mode": oct(mode & 0o7777), "size": len(data)})
            else:
                entries[dst] = CpioEntry(next_ino[0], mode, uid, gid, 1, 0, 0, 0, 0, 0, dst, data)
                next_ino[0] += 1
                report["added"].append({"path": dst, "mode": oct(mode & 0o7777), "size": len(data)})
        elif kind == "mkdir":
            mode = stat.S_IFDIR | int(op.get("mode", "0755"), 8)
            uid = int(op.get("uid", 0))
            gid = int(op.get("gid", 0))
            ensure_parent_dirs(entries, dst, next_ino)
            if dst not in entries:
                entries[dst] = CpioEntry(next_ino[0], mode, uid, gid, 2, 0, 0, 0, 0, 0, dst, b"")
                next_ino[0] += 1
                report["mkdir"].append({"path": dst, "mode": oct(mode & 0o7777)})
        elif kind == "symlink":
            target = op["target"].encode("utf-8")
            mode = stat.S_IFLNK | 0o777
            ensure_parent_dirs(entries, dst, next_ino)
            ino = entries[dst].ino if dst in entries else next_ino[0]
            if dst not in entries:
                next_ino[0] += 1
            entries[dst] = CpioEntry(ino, mode, 0, 0, 1, 0, 0, 0, 0, 0, dst, target)
            report["symlink"].append({"path": dst, "target": op["target"]})
        elif kind == "rm":
            if dst in entries:
                del entries[dst]
                report["removed"].append(dst)
        else:
            raise ValueError(f"Unknown cpio op: {kind}")

    out_bytes = write_cpio_newc(entries)
    open(cpio_out, "wb").write(out_bytes)
    report["total_entries"] = len(entries)
    report["cpio_size"] = len(out_bytes)
    report["cpio_sha256"] = sha256_bytes(out_bytes)
    return report


# ---------------- Repack & Diff ----------------

def compress_lz4_legacy(cpio_path: str, lz4_path: str):
    subprocess.run(["lz4", "-l", "-12", "-f", "-q", cpio_path, lz4_path], check=True)


def repack_image(unpacked_dir: str, out_img: str, ramdisk_cpio: str = None,
                 kernel_override: str = None, tail_mode: str = "seandroid-only",
                 avb_mode: str = "none", avb_key: str = None,
                 partition_size: int = None) -> dict:
    meta = json.load(open(os.path.join(unpacked_dir, "header.json")))
    psize = int(meta["page_size"])
    part_sz = int(partition_size or meta.get("partition_size") or SM_L705F_RECOVERY_SIZE)

    k = open(kernel_override or os.path.join(unpacked_dir, "kernel"), "rb").read()
    if ramdisk_cpio:
        lz4_tmp = os.path.join(unpacked_dir, "ramdisk.repacked.lz4")
        compress_lz4_legacy(ramdisk_cpio, lz4_tmp)
        r = open(lz4_tmp, "rb").read()
    else:
        r = open(os.path.join(unpacked_dir, "ramdisk.lz4"), "rb").read()
    sec_p = os.path.join(unpacked_dir, "second")
    s = open(sec_p, "rb").read() if os.path.exists(sec_p) else b""
    dtbo = open(os.path.join(unpacked_dir, "recovery_dtbo"), "rb").read()
    dtb = open(os.path.join(unpacked_dir, "dtb"), "rb").read()

    dtbo_off = psize + align_up(len(k), psize) + align_up(len(r), psize) + align_up(len(s), psize)
    boot_id = compute_boot_v2_id(k, r, s, dtbo, dtb)
    hdr = build_boot_v2_header(meta, len(k), len(r), len(s), len(dtbo), dtbo_off, len(dtb), boot_id)

    payload = bytearray()
    payload.extend(hdr)
    for blob in (k, r, s, dtbo, dtb):
        if blob:
            payload.extend(blob)
            pad = align_up(len(blob), psize) - len(blob)
            payload.extend(b"\x00" * pad)

    sections_end = len(payload)
    stock_tail_p = os.path.join(unpacked_dir, "samsung_tail.bin")
    stock_tail = open(stock_tail_p, "rb").read() if os.path.exists(stock_tail_p) else b""

    if tail_mode == "preserve":
        tail = stock_tail
    elif tail_mode == "seandroid-only":
        tail = b"SEANDROIDENFORCE"
    elif tail_mode == "none":
        tail = b""
    else:
        raise ValueError(f"Unknown tail_mode: {tail_mode}")

    # Align SEANDROIDENFORCE to 4096 boundary if non-empty (matches SM-L705F stock layout)
    if tail:
        pad4k = align_up(len(payload), 4096) - len(payload)
        payload.extend(b"\x00" * pad4k)
        se_off = len(payload)
        payload.extend(tail)
    else:
        se_off = None

    orig_image_size = len(payload)
    # Reserve space for AVB VBMeta (4096 align + 4096 block) + 64B footer
    max_payload = part_sz - 65536
    if orig_image_size > max_payload:
        raise RuntimeError(
            f"Repacked recovery payload ({orig_image_size} B) exceeds safe limit ({max_payload} B / {part_sz} B partition)"
        )

    out_buf = bytearray(part_sz)
    out_buf[:orig_image_size] = payload

    avb_report = {"mode": avb_mode}
    if avb_mode == "preserve":
        avb_f = meta.get("avb_footer")
        if not avb_f:
            raise RuntimeError("Cannot preserve AVB: stock image had no AVB footer")
        vb = open(os.path.join(unpacked_dir, "avb_vbmeta.bin"), "rb").read()
        ft = open(os.path.join(unpacked_dir, "avb_footer.bin"), "rb").read()
        vb_off = int(avb_f["vbmeta_offset"])
        out_buf[vb_off:vb_off + len(vb)] = vb
        out_buf[-AVB_FOOTER_SIZE:] = ft
        avb_report.update(avb_f)
    elif avb_mode == "sign":
        if not avb_key:
            raise ValueError("--avb-key is required when --avb-mode=sign")
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import avb_tool
        out_buf_bytes, avb_meta = avb_tool.sign_hash_footer_bytes(
            bytes(payload), partition_name="recovery", partition_size=part_sz,
            key_pem_path=avb_key, rollback_index=0, flags=0
        )
        out_buf = bytearray(out_buf_bytes)
        avb_report.update(avb_meta)
    elif avb_mode == "none":
        pass
    else:
        raise ValueError(f"Unknown avb_mode: {avb_mode}")

    os.makedirs(os.path.dirname(os.path.abspath(out_img)), exist_ok=True)
    open(out_img, "wb").write(out_buf)

    return {
        "output": out_img,
        "output_size": len(out_buf),
        "output_sha256": sha256_bytes(bytes(out_buf)),
        "partition_size": part_sz,
        "sections_end": sections_end,
        "payload_size": orig_image_size,
        "free_headroom_bytes": part_sz - orig_image_size,
        "seandroid_offset": se_off,
        "tail_mode": tail_mode,
        "kernel_sha256": sha256_bytes(k),
        "ramdisk_lz4_size": len(r),
        "ramdisk_lz4_sha256": sha256_bytes(r),
        "recovery_dtbo_offset": dtbo_off,
        "recovery_dtbo_sha256": sha256_bytes(dtbo),
        "dtb_sha256": sha256_bytes(dtb),
        "boot_id_hex": boot_id.hex(),
        "avb": avb_report,
    }


def diff_images(stock_img: str, mod_img: str) -> dict:
    with tempfile.TemporaryDirectory() as td:
        s_dir = os.path.join(td, "stock")
        m_dir = os.path.join(td, "mod")
        s_meta = unpack_image(stock_img, s_dir, decompress_ramdisk=True)
        m_meta = unpack_image(mod_img, m_dir, decompress_ramdisk=True)

        s_cpio = read_cpio_newc(open(os.path.join(s_dir, "ramdisk.cpio"), "rb").read())
        m_cpio = read_cpio_newc(open(os.path.join(m_dir, "ramdisk.cpio"), "rb").read())

        s_keys, m_keys = set(s_cpio.keys()), set(m_cpio.keys())
        added = sorted(m_keys - s_keys)
        removed = sorted(s_keys - m_keys)
        modified = []
        for k in sorted(s_keys & m_keys):
            se, me = s_cpio[k], m_cpio[k]
            if se.data != me.data or se.mode != me.mode or se.uid != me.uid or se.gid != me.gid:
                modified.append({
                    "path": k,
                    "stock_size": len(se.data),
                    "mod_size": len(me.data),
                    "stock_mode": oct(se.mode),
                    "mod_mode": oct(me.mode),
                })

        return {
            "stock_sha256": s_meta["image_sha256"],
            "mod_sha256": m_meta["image_sha256"],
            "size_match": s_meta["partition_size"] == m_meta["partition_size"],
            "kernel_identical": s_meta["kernel_sha256"] == m_meta["kernel_sha256"],
            "dtb_identical": s_meta["dtb_sha256"] == m_meta["dtb_sha256"],
            "recovery_dtbo_identical": s_meta["recovery_dtbo_sha256"] == m_meta["recovery_dtbo_sha256"],
            "header_version_match": s_meta["header_version"] == m_meta["header_version"],
            "page_size_match": s_meta["page_size"] == m_meta["page_size"],
            "stock_ramdisk_lz4_bytes": s_meta["ramdisk_size"],
            "mod_ramdisk_lz4_bytes": m_meta["ramdisk_size"],
            "ramdisk_delta_bytes": m_meta["ramdisk_size"] - s_meta["ramdisk_size"],
            "mod_free_headroom_bytes": m_meta["partition_size"] - m_meta["sections_end"],
            "ramdisk_added": [
                {"path": p, "mode": oct(m_cpio[p].mode), "size": len(m_cpio[p].data)} for p in added
            ],
            "ramdisk_removed": removed,
            "ramdisk_modified": modified,
        }


def make_tar_md5(img_path: str, out_tar_md5: str, member_name: str = "recovery.img.lz4") -> dict:
    with tempfile.TemporaryDirectory() as td:
        lz4_path = os.path.join(td, member_name)
        # Odin/Samsung AP packages use standard LZ4 frame with B6 block size + content size
        subprocess.run(["lz4", "-B6", "--content-size", "-f", "-q", img_path, lz4_path], check=True)
        raw_tar = os.path.join(td, "out.tar")
        with tarfile.open(raw_tar, "w", format=tarfile.GNU_FORMAT) as tf:
            ti = tf.gettarinfo(lz4_path, arcname=member_name)
            ti.uid = 0
            ti.gid = 0
            ti.uname = "root"
            ti.gname = "root"
            ti.mtime = 0
            with open(lz4_path, "rb") as fh:
                tf.addfile(ti, fh)
        tar_bytes = open(raw_tar, "rb").read()
        md5_hex = hashlib.md5(tar_bytes).hexdigest()
        trailer = f"{md5_hex}  {os.path.basename(out_tar_md5)[:-4]}\n".encode("ascii")
        os.makedirs(os.path.dirname(os.path.abspath(out_tar_md5)), exist_ok=True)
        open(out_tar_md5, "wb").write(tar_bytes + trailer)
        return {
            "tar_md5": out_tar_md5,
            "odin_md5": md5_hex,
            "sha256": sha256_file(out_tar_md5),
            "bytes": os.path.getsize(out_tar_md5),
        }


def main():
    ap = argparse.ArgumentParser(description="SM-L705F Boot Image v2 & CPIO tool")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_unp = sub.add_parser("unpack")
    p_unp.add_argument("image")
    p_unp.add_argument("outdir")
    p_unp.add_argument("--no-decompress", action="store_true")

    p_rep = sub.add_parser("repack")
    p_rep.add_argument("unpacked_dir")
    p_rep.add_argument("out_image")
    p_rep.add_argument("--ramdisk-cpio")
    p_rep.add_argument("--kernel")
    p_rep.add_argument("--tail-mode", choices=["preserve", "seandroid-only", "none"], default="seandroid-only")
    p_rep.add_argument("--avb-mode", choices=["none", "preserve", "sign"], default="none")
    p_rep.add_argument("--avb-key")
    p_rep.add_argument("--partition-size", type=int)

    p_cpio = sub.add_parser("cpio-patch")
    p_cpio.add_argument("cpio_in")
    p_cpio.add_argument("cpio_out")
    p_cpio.add_argument("--ops-json", required=True)

    p_diff = sub.add_parser("diff")
    p_diff.add_argument("stock_img")
    p_diff.add_argument("mod_img")

    p_tar = sub.add_parser("tar-md5")
    p_tar.add_argument("image")
    p_tar.add_argument("out_tar_md5")

    args = ap.parse_args()
    if args.cmd == "unpack":
        print(json.dumps(unpack_image(args.image, args.outdir, not args.no_decompress), indent=2))
    elif args.cmd == "repack":
        print(json.dumps(repack_image(
            args.unpacked_dir, args.out_image,
            ramdisk_cpio=args.ramdisk_cpio,
            kernel_override=args.kernel,
            tail_mode=args.tail_mode,
            avb_mode=args.avb_mode,
            avb_key=args.avb_key,
            partition_size=args.partition_size,
        ), indent=2))
    elif args.cmd == "cpio-patch":
        ops = json.load(open(args.ops_json))
        print(json.dumps(patch_cpio(args.cpio_in, args.cpio_out, ops), indent=2))
    elif args.cmd == "diff":
        print(json.dumps(diff_images(args.stock_img, args.mod_img), indent=2))
    elif args.cmd == "tar-md5":
        print(json.dumps(make_tar_md5(args.image, args.out_tar_md5), indent=2))


if __name__ == "__main__":
    main()
