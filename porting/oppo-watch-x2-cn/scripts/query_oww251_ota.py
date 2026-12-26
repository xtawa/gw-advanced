#!/usr/bin/env python3
"""Query official OPPO Watch X2 (OWW251 / OPWW251) OTA updates from iota.coloros.com.

Implements the exact HeyOTA AES-128-CTR + START_KEYS protocol reverse-engineered
from OWW251 /system/priv-app/HeyOTA/HeyOTA.apk.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import random
import string
import sys
import time
import urllib.error
import urllib.request
import uuid

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

START_KEYS = [
    "oppo1997",
    "baed2017",
    "java7865",
    "231uiedn",
    "09e32ji6",
    "0oiu3jdy",
    "0pej387l",
    "2dkliuyt",
    "20odiuye",
    "87j3id7w",
]

DEFAULT_OTA_VERSION = "OWW251_11.A.125_1250_202504302330"
DEFAULT_ROM_VERSION = "OWW251_11_A.125"
DEFAULT_COLOROS_VERSION = "V7.0"
DEFAULT_ENDPOINT = "https://iota.coloros.com/post/Query_Update"


def gen_token() -> str:
    chars = string.ascii_letters + string.digits
    return str(random.randint(0, 9)) + "".join(random.choice(chars) for _ in range(14))


def derive_key(token: str) -> str:
    return START_KEYS[int(token[0])] + token[4:12]


def aes_ctr_encrypt(plain: str, key: str) -> str:
    kb = key.encode("utf-8")
    iv = hashlib.md5(kb).digest()
    enc = Cipher(algorithms.AES(kb), modes.CTR(iv)).encryptor()
    ct = enc.update(plain.encode("utf-8")) + enc.finalize()
    return base64.b64encode(ct).decode("ascii")


def aes_ctr_decrypt(b64: str, key: str) -> str:
    kb = key.encode("utf-8")
    iv = hashlib.md5(kb).digest()
    dec = Cipher(algorithms.AES(kb), modes.CTR(iv)).decryptor()
    pt = dec.update(base64.b64decode(b64)) + dec.finalize()
    return pt.decode("utf-8")


def query_update(
    ota_version: str,
    rom_version: str,
    coloros_version: str = DEFAULT_COLOROS_VERSION,
    req_type: str = "1",
    endpoint: str = DEFAULT_ENDPOINT,
) -> dict | None:
    prefix = ota_version.split("_")[0]
    payload = {
        "version": "2",
        "otaPrefix": prefix,
        "otaVersion": ota_version,
        "mode": 0,
        "productName": prefix,
        "language": "zh-CN",
        "time": int(time.time() * 1000),
        "romVersion": rom_version,
        "androidVersion": "Android11",
        "colorOSVersion": coloros_version,
        "registrationId": "unknown",
        "type": req_type,
        "imei": uuid.uuid4().hex.upper(),
    }
    token = gen_token()
    key = derive_key(token)
    body = json.dumps(
        {
            "version": "4",
            "params": aes_ctr_encrypt(json.dumps(payload, separators=(",", ":")), key) + token,
        }
    ).encode("utf-8")
    req = urllib.request.Request(
        endpoint,
        data=body,
        headers={"Content-Type": "application/json; charset=UTF-8"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=20) as resp:
            raw = json.loads(resp.read().decode("utf-8"))
            enc_resp = raw["resps"]
            return json.loads(aes_ctr_decrypt(enc_resp[:-15], derive_key(enc_resp[-15:])))
    except urllib.error.HTTPError as exc:
        if exc.code == 304:
            return None
        raise


def main() -> int:
    ap = argparse.ArgumentParser(description="Query official OPPO Watch X2 OTA updates")
    ap.add_argument("--ota-version", default=DEFAULT_OTA_VERSION)
    ap.add_argument("--rom-version", default=DEFAULT_ROM_VERSION)
    ap.add_argument("--coloros", default=DEFAULT_COLOROS_VERSION)
    ap.add_argument("--type", default="1", choices=["0", "1"], help="0=incremental, 1=full")
    args = ap.parse_args()

    res = query_update(args.ota_version, args.rom_version, args.coloros, args.type)
    if not res:
        print("No newer update available (HTTP 304).")
        return 0
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
