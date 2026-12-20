#!/usr/bin/env python3
"""
GW-Advanced AVB v1.0 Hash Footer Inspector, Verifier, and SHA256_RSA4096 Signer.

Implements the exact Android Verified Boot 2.0 (AVB0 / AVBf) wire specification
for Hash Descriptors and SHA256_RSA4096 signatures so SM-L705F boot/recovery
images can be inspected, verified, and signed offline without external avbtool.
"""

import argparse
import hashlib
import json
import os
import struct
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

AVB_MAGIC = b"AVB0"
AVB_FOOTER_MAGIC = b"AVBf"
AVB_HEADER_SIZE = 256
AVB_FOOTER_SIZE = 64
AVB_ALG_NONE = 0
AVB_ALG_SHA256_RSA4096 = 2
AVB_DESC_TAG_HASH = 2


def align_up(n: int, a: int) -> int:
    return ((n + a - 1) // a) * a


def encode_avb_rsa_pubkey(pub: rsa.RSAPublicKey) -> bytes:
    """Encode RSA-4096 public key in libavb AvbRSAPublicKeyHeader format."""
    nums = pub.public_numbers()
    n = nums.n
    key_num_bits = pub.key_size
    num_bytes = key_num_bits // 8
    b = 1 << 32
    n0inv = (-pow(n, -1, b)) % b
    r = 1 << key_num_bits
    rr = pow(r, 2, n)
    return (
        struct.pack(">II", key_num_bits, n0inv)
        + n.to_bytes(num_bytes, "big")
        + rr.to_bytes(num_bytes, "big")
    )


def parse_avb_image(img_path: str) -> dict:
    data = open(img_path, "rb").read()
    res = {"file": img_path, "size": len(data), "has_footer": False}
    footer = data[-AVB_FOOTER_SIZE:]
    if footer[:4] == AVB_FOOTER_MAGIC:
        f_maj, f_min, orig_sz, vb_off, vb_sz = struct.unpack(">IIQQQ", footer[4:36])
        res["has_footer"] = True
        res["footer"] = {
            "version": f"{f_maj}.{f_min}",
            "original_image_size": orig_sz,
            "vbmeta_offset": vb_off,
            "vbmeta_size": vb_sz,
        }
        vb = data[vb_off:vb_off + vb_sz]
    elif data[:4] == AVB_MAGIC:
        vb = data
    else:
        return res

    if vb[:4] != AVB_MAGIC:
        res["error"] = f"Bad VBMeta magic: {vb[:4]!r}"
        return res

    (req_maj, req_min, auth_sz, aux_sz, alg_type,
     hash_off, hash_sz, sig_off, sig_sz,
     pk_off, pk_sz, pk_meta_off, pk_meta_sz,
     desc_off, desc_sz, rollback_idx, flags, rbl_loc) = struct.unpack(">IIQQIQQQQQQQQQQQII", vb[4:128])
    release_str = vb[128:176].split(b"\x00", 1)[0].decode("ascii", "replace")

    auth_block = vb[AVB_HEADER_SIZE:AVB_HEADER_SIZE + auth_sz]
    aux_block = vb[AVB_HEADER_SIZE + auth_sz:AVB_HEADER_SIZE + auth_sz + aux_sz]
    pk_bytes = aux_block[pk_off:pk_off + pk_sz]
    desc_bytes = aux_block[desc_off:desc_off + desc_sz]

    # Verify VBMeta header+aux hash matches auth block
    calc_hash = hashlib.sha256(vb[:AVB_HEADER_SIZE] + aux_block).digest()
    stored_hash = auth_block[hash_off:hash_off + hash_sz]
    vbmeta_hash_ok = (calc_hash == stored_hash) if hash_sz == 32 else False

    descriptors = []
    pos = 0
    while pos + 16 <= len(desc_bytes):
        tag, num_following = struct.unpack(">QQ", desc_bytes[pos:pos + 16])
        body = desc_bytes[pos + 16:pos + 16 + num_following]
        pos += 16 + num_following
        if tag == AVB_DESC_TAG_HASH:
            img_sz = struct.unpack(">Q", body[:8])[0]
            halg = body[8:40].split(b"\x00", 1)[0].decode("ascii", "replace")
            pn_len, salt_len, dig_len, dflags = struct.unpack(">IIII", body[40:56])
            off = 56 + 60  # 60 reserved bytes
            pname = body[off:off + pn_len].decode("ascii", "replace"); off += pn_len
            salt = body[off:off + salt_len]; off += salt_len
            digest = body[off:off + dig_len]
            digest_ok = None
            if res["has_footer"] and halg == "sha256":
                h = hashlib.sha256()
                h.update(salt)
                h.update(data[:img_sz])
                digest_ok = (h.digest() == digest)
            descriptors.append({
                "type": "hash",
                "partition_name": pname,
                "image_size": img_sz,
                "hash_algorithm": halg,
                "salt": salt.hex(),
                "digest": digest.hex(),
                "flags": dflags,
                "digest_verified": digest_ok,
            })
        else:
            descriptors.append({"type": f"tag_{tag}", "size": num_following})

    res["vbmeta"] = {
        "required_libavb": f"{req_maj}.{req_min}",
        "algorithm_type": alg_type,
        "rollback_index": rollback_idx,
        "rollback_index_location": rbl_loc,
        "flags": flags,
        "release_string": release_str,
        "public_key_sha1": hashlib.sha1(pk_bytes).hexdigest() if pk_bytes else None,
        "public_key_sha256": hashlib.sha256(pk_bytes).hexdigest() if pk_bytes else None,
        "vbmeta_hash_verified": vbmeta_hash_ok,
        "descriptors": descriptors,
    }
    return res


def sign_hash_footer_bytes(payload: bytes, partition_name: str, partition_size: int,
                           key_pem_path: str, rollback_index: int = 0,
                           flags: int = 0, salt: bytes = None) -> tuple:
    """Sign raw payload with AVB 1.0 SHA256_RSA4096 Hash Descriptor + AVBf footer."""
    priv = serialization.load_pem_private_key(open(key_pem_path, "rb").read(), password=None)
    if not isinstance(priv, rsa.RSAPrivateKey) or priv.key_size != 4096:
        raise ValueError("AVB SHA256_RSA4096 requires an RSA-4096 private key")
    pub_avb = encode_avb_rsa_pubkey(priv.public_key())

    # Deterministic salt derived from payload sha256 unless provided (ensures reproducible builds)
    if salt is None:
        salt = hashlib.sha256(b"gw-advanced-avb-salt:" + partition_name.encode() + payload).digest()
    digest = hashlib.sha256(salt + payload).digest()

    pname_b = partition_name.encode("ascii")
    hash_alg_b = b"sha256".ljust(32, b"\x00")
    desc_body = (
        struct.pack(">Q", len(payload))
        + hash_alg_b
        + struct.pack(">IIII", len(pname_b), len(salt), len(digest), 0)
        + b"\x00" * 60
        + pname_b
        + salt
        + digest
    )
    desc_body_padded = desc_body + b"\x00" * (align_up(len(desc_body), 8) - len(desc_body))
    desc = struct.pack(">QQ", AVB_DESC_TAG_HASH, len(desc_body_padded)) + desc_body_padded

    # Auxiliary block: descriptors followed by public key, padded to 64-byte multiple
    desc_off = 0
    desc_sz = len(desc)
    pk_off = desc_sz
    pk_sz = len(pub_avb)
    aux_raw = desc + pub_avb
    aux_sz = align_up(len(aux_raw), 64)
    aux_block = aux_raw.ljust(aux_sz, b"\x00")

    # Authentication block: 32-byte SHA-256 hash + 512-byte RSA-4096 sig, padded to 64-byte multiple (576 B)
    hash_off = 0
    hash_sz = 32
    sig_off = 32
    sig_sz = 512
    auth_sz = align_up(sig_off + sig_sz, 64)

    hdr = bytearray(AVB_HEADER_SIZE)
    hdr[0:4] = AVB_MAGIC
    struct.pack_into(
        ">IIQQIQQQQQQQQQQQII", hdr, 4,
        1, 0,
        auth_sz, aux_sz,
        AVB_ALG_SHA256_RSA4096,
        hash_off, hash_sz,
        sig_off, sig_sz,
        pk_off, pk_sz,
        0, 0,
        desc_off, desc_sz,
        rollback_index, flags, 0,
    )
    rel = b"gw-advanced avb 1.0"
    hdr[128:128 + len(rel)] = rel

    to_hash = bytes(hdr) + aux_block
    vb_hash = hashlib.sha256(to_hash).digest()
    vb_sig = priv.sign(to_hash, padding.PKCS1v15(), hashes.SHA256())
    assert len(vb_sig) == 512

    auth_block = (vb_hash + vb_sig).ljust(auth_sz, b"\x00")
    vbmeta = bytes(hdr) + auth_block + aux_block
    vb_off = align_up(len(payload), 4096)
    vb_sz = len(vbmeta)

    if vb_off + vb_sz + AVB_FOOTER_SIZE > partition_size:
        raise RuntimeError("Payload + VBMeta exceeds partition size")

    footer = bytearray(AVB_FOOTER_SIZE)
    footer[0:4] = AVB_FOOTER_MAGIC
    struct.pack_into(">IIQQQ", footer, 4, 1, 0, len(payload), vb_off, vb_sz)

    out = bytearray(partition_size)
    out[:len(payload)] = payload
    out[vb_off:vb_off + vb_sz] = vbmeta
    out[-AVB_FOOTER_SIZE:] = footer

    meta = {
        "algorithm": "SHA256_RSA4096",
        "original_image_size": len(payload),
        "vbmeta_offset": vb_off,
        "vbmeta_size": vb_sz,
        "public_key_sha1": hashlib.sha1(pub_avb).hexdigest(),
        "digest": digest.hex(),
        "salt": salt.hex(),
    }
    return bytes(out), meta


def main():
    ap = argparse.ArgumentParser(description="GW-Advanced AVB v1.0 inspect/verify/sign tool")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect")
    p_ins.add_argument("image")

    p_gen = sub.add_parser("gen-test-key")
    p_gen.add_argument("out_pem")

    args = ap.parse_args()
    if args.cmd == "inspect":
        print(json.dumps(parse_avb_image(args.image), indent=2))
    elif args.cmd == "gen-test-key":
        key = rsa.generate_private_key(public_exponent=65537, key_size=4096)
        pem = key.private_bytes(
            serialization.Encoding.PEM,
            serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        )
        os.makedirs(os.path.dirname(os.path.abspath(args.out_pem)), exist_ok=True)
        with open(args.out_pem, "wb") as f:
            f.write(pem)
        os.chmod(args.out_pem, 0o600)
        print(f"Generated ephemeral RSA-4096 test key at {args.out_pem}")


if __name__ == "__main__":
    main()
