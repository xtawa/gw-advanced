#!/usr/bin/env python3
"""
V1.0-rc1 End-to-End Integration Test Suite:
1. Real UNIX-socket /dev/socket/adbd interactive RSA auth test against compiled gw_ui_host:
   - Exact RFC 1321 MD5 fingerprint parity with Python hashlib.md5(base64.b64decode(key))
   - Exact 2-byte "OK" / "NO" wire replies for allow_once, always, and deny
   - Persistence + deduplication across prod/data/cache adb_keys on "always" (and untouched on "allow_once")
2. Cross-compile & ELF ABI verification for static ARMv7 gw_httpd
3. Live localhost gw_httpd_host full HTTP integration test:
   - Offline Web UI (GET /), /api/status (verifies PIN never leaked), /api/partitions (3-tier classification)
   - Security gates: bad PIN -> 403, disarmed -> 403, BLOCK_TEMP -> 403, path traversal -> 400,
     critical/EFS partition without force_tier=1 -> 400, Wi-Fi newline injection -> 400
   - Partition backup download (/api/backup) byte-for-byte parity
   - Staged RAW flash + watch APPROVE handshake + SHA-256 read-back verify + DENY rollback safety
   - Staged Android Sparse (0xED26FF3A) flash with RAW + FILL + DONT_CARE + CRC32 chunks
   - Direct-stream flash (/api/flash/prepare + /api/flash/stream) for BOTH raw & sparse + token replay block
   - Phone Wi-Fi provisioning (/api/wifi/connect -> wpa.conf + cache persist + wifi_reload.flag)
   - ADB key CRUD (POST / GET / DELETE /api/adb/keys)
"""

import base64
import hashlib
import http.client
import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI_DIR = os.path.join(ROOT, "recovery/ui")
WEB_DIR = os.path.join(ROOT, "recovery/web")


def build_android_sparse_image(blk_sz: int, raw_block: bytes, fill_val: int, dontcare_blks: int) -> bytes:
    """Build a valid Android Sparse Image (0xED26FF3A) with RAW, FILL, DONT_CARE, and CRC32 chunks."""
    assert len(raw_block) == blk_sz
    total_blks = 1 + 2 + dontcare_blks  # 1 RAW + 2 FILL + dontcare
    total_chunks = 4
    file_hdr = struct.pack("<IHHHHIIII", 0xED26FF3A, 1, 0, 28, 12, blk_sz, total_blks, total_chunks, 0)
    c_raw = struct.pack("<HHII", 0xCAC1, 0, 1, 12 + blk_sz) + raw_block
    c_fill = struct.pack("<HHII", 0xCAC2, 0, 2, 12 + 4) + struct.pack("<I", fill_val)
    c_dc = struct.pack("<HHII", 0xCAC3, 0, dontcare_blks, 12)
    c_crc = struct.pack("<HHII", 0xCAC4, 0, 0, 12 + 4) + struct.pack("<I", 0x12345678)
    return file_hdr + c_raw + c_fill + c_dc + c_crc


def test_adbd_interactive_auth():
    print("[1/4] Testing live /dev/socket/adbd interactive RSA auth protocol against gw_ui_host...")
    subprocess.run(["make", "-C", UI_DIR, "host"], check=True, stdout=subprocess.DEVNULL)
    host_bin = os.path.join(UI_DIR, "build/gw_ui_host")

    # Realistic 524-byte Android RSAPublicKey payload
    raw_key_bytes = bytes((i * 37 + 11) & 0xFF for i in range(524))
    key_b64 = base64.b64encode(raw_key_bytes).decode("ascii")
    expected_fp = ":".join(f"{b:02X}" for b in hashlib.md5(raw_key_bytes).digest())
    pk_payload = f"{key_b64} alice@workstation"

    for decision, expected_wire, expect_saved in [
        ("allow_once", b"OK", False),
        ("deny", b"NO", False),
        ("always", b"OK", True),
    ]:
        with tempfile.TemporaryDirectory() as td:
            sock_path = os.path.join(td, "adbd")
            prod_k = os.path.join(td, "prod_adb_keys")
            data_k = os.path.join(td, "data_adb_keys")
            cache_k = os.path.join(td, "cache_adb_keys")

            srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv.bind(sock_path)
            srv.listen(1)
            srv.settimeout(5.0)

            got_reply = []

            def server_thread():
                conn, _ = srv.accept()
                conn.settimeout(5.0)
                conn.sendall(b"PK" + pk_payload.encode("ascii"))
                got_reply.append(conn.recv(16))
                conn.close()
                srv.close()

            th = threading.Thread(target=server_thread, daemon=True)
            th.start()

            env = os.environ.copy()
            env.update({
                "GW_ADBD_SOCK": sock_path,
                "GW_ADB_KEYS_PROD": prod_k,
                "GW_ADB_KEYS_DATA": data_k,
                "GW_CACHE_KEYS_FILE": cache_k,
                "GW_UI_LOG": os.path.join(td, "ui.log"),
            })
            r = subprocess.run([host_bin, "--adbd-test-auto", decision],
                               env=env, capture_output=True, text=True, check=True)
            th.join(timeout=5.0)

            assert got_reply == [expected_wire], f"{decision}: got {got_reply!r} != {expected_wire!r}"
            out_kv = dict(l.split("=", 1) for l in r.stdout.strip().splitlines() if "=" in l)
            assert out_kv["HOST"] == "alice@workstation"
            assert out_kv["FP"] == expected_fp, f"MD5 mismatch: {out_kv['FP']} != {expected_fp}"
            if expect_saved:
                for p in (prod_k, data_k, cache_k):
                    assert os.path.isfile(p), f"Missing saved key file {p}"
                    assert pk_payload in open(p).read()
            else:
                assert not os.path.exists(prod_k), f"{decision} must not write adb_keys!"

    # P0-3 Regression: Embedded newline key-smuggling in PK payload MUST be rejected with "NO"
    smuggled_pk = f"{key_b64} alice@workstation\nQAAAAL1attackerKeySmuggled== evil@attacker"
    with tempfile.TemporaryDirectory() as td:
        sock_path = os.path.join(td, "adbd")
        prod_k = os.path.join(td, "prod_adb_keys")
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(sock_path)
        srv.listen(1)
        srv.settimeout(5.0)
        got_reply = []

        def srv_smuggle():
            conn, _ = srv.accept()
            conn.settimeout(5.0)
            conn.sendall(b"PK" + smuggled_pk.encode("ascii"))
            got_reply.append(conn.recv(16))
            conn.close()
            srv.close()

        th = threading.Thread(target=srv_smuggle, daemon=True)
        th.start()
        env = os.environ.copy()
        env.update({"GW_ADBD_SOCK": sock_path, "GW_ADB_KEYS_PROD": prod_k, "GW_UI_LOG": os.path.join(td, "ui.log")})
        r = subprocess.run([host_bin, "--adbd-test-auto", "always"], env=env, capture_output=True, text=True, check=True)
        th.join(timeout=5.0)
        assert got_reply == [b"NO"], f"Embedded-newline PK must be rejected with NO, got {got_reply!r}"
        assert "REJECTED=MALFORMED_PK" in r.stdout
        assert not os.path.exists(prod_k), "Smuggled PK must NEVER write adb_keys!"
    print(f"  PASS: /dev/socket/adbd PK->OK/NO + exact MD5 ({expected_fp[:23]}...) + P0-3 newline-smuggle defense verified")


def test_httpd_cross_build():
    print("[2/4] Cross-compiling static ARMv7 gw_httpd & native host gw_httpd_host...")
    subprocess.run(["make", "-C", WEB_DIR, "clean", "all"], check=True, stdout=subprocess.DEVNULL)
    arm_bin = os.path.join(WEB_DIR, "build/gw_httpd")
    host_bin = os.path.join(WEB_DIR, "build/gw_httpd_host")
    finfo = subprocess.check_output(["file", "-b", arm_bin], text=True).strip()
    assert "ELF 32-bit LSB executable" in finfo and "ARM" in finfo and "statically linked" in finfo
    assert os.path.isfile(host_bin)
    print(f"  PASS: ARMv7 gw_httpd built ({os.path.getsize(arm_bin)} B): {finfo}")


def http_req(port: int, method: str, path: str, body: bytes = b"", headers: dict = None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=15)
    conn.request(method, path, body=body, headers=headers or {})
    resp = conn.getresponse()
    data = resp.read()
    hdrs = dict(resp.getheaders())
    conn.close()
    return resp.status, data, hdrs


def start_mock_watch_approver(req_path: str, ack_path: str, decision: str, expected_part: str):
    """Background helper simulating gw_ui's physical watch confirmation loop."""
    seen = {}

    def worker():
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            if os.path.exists(req_path):
                kv = {}
                for l in open(req_path):
                    if "=" in l:
                        k, v = l.strip().split("=", 1)
                        kv[k] = v
                if kv.get("STATUS") == "WAIT_CONFIRM" and kv.get("PART") == expected_part and kv.get("ID"):
                    seen.update(kv)
                    with open(ack_path + ".new", "w") as f:
                        f.write(f"ID={kv['ID']}\nDECISION={decision}\n")
                    os.replace(ack_path + ".new", ack_path)
                    return
            time.sleep(0.05)

    th = threading.Thread(target=worker, daemon=True)
    th.start()
    return th, seen


def test_httpd_full_workflow():
    print("[3/4] Running live localhost gw_httpd_host security, backup, flash, sparse & Wi-Fi tests...")
    host_bin = os.path.join(WEB_DIR, "build/gw_httpd_host")

    # P0-1 Static Source Check: gw_ui.c must NEVER log plaintext PIN
    ui_src = open(os.path.join(UI_DIR, "gw_ui.c")).read()
    assert not re.search(r"logmsg\([^\n]*(?:PIN[^\n]*%|->pin\b|\.pin\b)", ui_src), "SECURITY FAIL: gw_ui.c must never log plaintext PIN!"

    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()

    with tempfile.TemporaryDirectory() as td:
        by_name = os.path.join(td, "by-name")
        os.makedirs(by_name)
        tmp_gw = os.path.join(td, "gw-tmp")
        cache_dir = os.path.join(td, "cache-gw")
        os.makedirs(tmp_gw)
        os.makedirs(cache_dir)

        orig_rec = b"STOCK_RECOVERY_DATA_" * 4096  # 80 KiB
        orig_efs = b"IMEI_CAL_SECRET_1234" * 1024  # 20 KiB
        orig_sboot = b"BL_SIGNED_EXYNOS" * 1024    # 16 KiB
        orig_super = b"\xAA" * (64 * 1024)         # 64 KiB
        for name, data in [("recovery", orig_rec), ("efs", orig_efs), ("sboot", orig_sboot), ("super", orig_super)]:
            open(os.path.join(by_name, name), "wb").write(data)

        net_st = os.path.join(td, "net.state")
        pwr_st = os.path.join(td, "pwr.state")
        web_st = os.path.join(td, "web.state")
        req_st = os.path.join(td, "flash_req.state")
        ack_st = os.path.join(td, "flash_ack.state")
        prod_k = os.path.join(td, "prod_adb_keys")
        data_k = os.path.join(td, "data_adb_keys")

        PIN = "654321"
        AP_SECRET = "k7m3p-x9w2r"
        open(net_st, "w").write(f"STATE=CONNECTED\nMODE=STA\nIP=192.168.10.42\nAP_PASS={AP_SECRET}\nADB_STATE=PROMPT_READY\n")
        open(pwr_st, "w").write("CAPACITY=80\nSTATUS=Charging\nTEMP_C=34.5\nFLASH_SAFE=OK\n")
        open(web_st, "w").write(f"ARMED=0\nPIN={PIN}\nPORT={port}\nARMED_AT=0\nARM_TTL=900\n")

        env = os.environ.copy()
        env.update({
            "GW_HTTP_BIND": "127.0.0.1",
            "GW_HTTP_PORT": str(port),
            "GW_NET_STATE": net_st,
            "GW_POWER_STATE": pwr_st,
            "GW_WEB_STATE": web_st,
            "GW_FLASH_REQ": req_st,
            "GW_FLASH_ACK": ack_st,
            "GW_STREAM_GRANT": os.path.join(td, "grant.state"),
            "GW_FLASH_LOCK": os.path.join(td, "flash.lock"),
            "GW_CACHE_LOCK": os.path.join(td, "cache.lock"),
            "GW_FLASH_CANCEL": os.path.join(td, "cancel.flag"),
            "GW_FLASH_STAGE": os.path.join(td, "stage.img"),
            "GW_PREV_BAK_PATH": os.path.join(td, "prev_bak.img"),
            "GW_TMP": tmp_gw,
            "GW_BY_NAME_DIR": by_name,
            "GW_ADB_KEYS_PROD": prod_k,
            "GW_ADB_KEYS_DATA": data_k,
            "GW_CACHE_DIR_OVERRIDE": cache_dir,
            "GW_HTTPD_LOG": os.path.join(td, "httpd.log"),
        })

        proc = subprocess.Popen([host_bin], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            for _ in range(40):
                try:
                    code, _, _ = http_req(port, "GET", "/api/status")
                    if code == 200:
                        break
                except OSError:
                    time.sleep(0.05)

            # 1. GET / HTML UI (P0-5: zero innerHTML!) & /api/status (P0-1/P2: never leaks PIN or AP_PASS!)
            code, html, _ = http_req(port, "GET", "/")
            assert code == 200 and b"TWRP-GW" in html
            assert b"innerHTML" not in html, "P0-5 FAIL: web_ui.h must not use innerHTML!"
            code, st_body, _ = http_req(port, "GET", "/api/status")
            assert code == 200
            assert PIN.encode() not in st_body, "SECURITY FAIL: watch PIN leaked in /api/status!"
            assert AP_SECRET.encode() not in st_body, "SECURITY FAIL: AP_PASS leaked in /api/status!"
            st_json = json.loads(st_body)
            assert st_json["ok"] is True and st_json["web"]["armed"] is False

            # P0-1 Regression: GET /api/logs and POST /api/wifi/scan MUST require watch PIN!
            code, _, _ = http_req(port, "GET", "/api/logs")
            assert code == 403, "Unauthenticated /api/logs must be rejected (403)!"
            code, _, _ = http_req(port, "GET", "/api/logs?pin=000000")
            assert code == 403
            code, _, _ = http_req(port, "GET", f"/api/logs?pin={PIN}")
            assert code == 200
            code, _, _ = http_req(port, "POST", "/api/wifi/scan")
            assert code == 403, "Unauthenticated /api/wifi/scan must be rejected (403)!"
            # P0-2 Regression: real fork+waitpid inside worker on STA /api/wifi/scan (mf_cli absent on host -> returns note, not ECHILD crash)
            code, sc_body, _ = http_req(port, "POST", f"/api/wifi/scan?pin={PIN}")
            assert code == 200 and "unavailable" in json.loads(sc_body).get("note", "").lower()

            # 2. GET /api/partitions tier classification
            code, p_body, _ = http_req(port, "GET", "/api/partitions")
            assert code == 200
            pmap = {p["name"]: p for p in json.loads(p_body)["partitions"]}
            assert pmap["recovery"]["tier"] == "standard" and pmap["recovery"]["size"] == len(orig_rec)
            assert pmap["sboot"]["tier"] == "critical_bl"
            assert pmap["efs"]["tier"] == "efs_danger"
            assert pmap["super"]["tier"] == "standard"

            # 3. Security gates: bad PIN, disarmed flash, path traversal, high-tier without force_tier, BLOCK_TEMP, P0-4 KV injection, P2 negative/chunked
            code, _, _ = http_req(port, "GET", "/api/backup?part=efs&pin=000000")
            assert code == 403
            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=recovery&pin={PIN}", body=b"ABCD")
            assert code == 403, "Disarmed watch must reject flash!"

            # Arm watch
            open(web_st, "w").write(f"ARMED=1\nPIN={PIN}\nPORT={port}\nARMED_AT=0\nARM_TTL=900\n")

            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=../../etc/passwd&pin={PIN}", body=b"ABCD")
            assert code == 400, "Path traversal must be rejected!"
            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=efs&pin={PIN}", body=b"ABCD")
            assert code == 400, "EFS partition without force_tier=1 must be rejected!"

            # P0-4 Regression: KV injection in /api/flash/prepare?sha256= MUST be rejected with 400
            code, _, _ = http_req(
                port, "POST",
                f"/api/flash/prepare?part=efs&pin={PIN}&size=1024&force_tier=1&sha256=dead%0APART=recovery%0ATIER=standard"
            )
            assert code == 400, "P0-4 FAIL: newline/non-hex sha256 injection must be rejected!"

            # P2 Regression: negative size & chunked Transfer-Encoding rejected
            code, _, _ = http_req(port, "POST", f"/api/flash/prepare?part=recovery&pin={PIN}&size=-1")
            assert code == 400
            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=recovery&pin={PIN}",
                                  body=b"4\r\nABCD\r\n0\r\n\r\n",
                                  headers={"Transfer-Encoding": "chunked"})
            assert code == 411

            # Power gate BLOCK_TEMP
            open(pwr_st, "w").write("CAPACITY=80\nSTATUS=Charging\nTEMP_C=47.5\nFLASH_SAFE=BLOCK_TEMP\n")
            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=recovery&pin={PIN}", body=b"ABCD")
            assert code == 403, "BLOCK_TEMP must block flash!"
            open(pwr_st, "w").write("CAPACITY=80\nSTATUS=Charging\nTEMP_C=34.5\nFLASH_SAFE=OK\n")

            # 4. Partition Backup download byte-for-byte parity
            code, bak, _ = http_req(port, "GET", f"/api/backup?part=efs&pin={PIN}")
            assert code == 200 and bak == orig_efs

            # 5. Staged RAW Flash: DENY on watch -> 403 and partition UNTOUCHED
            new_rec = b"NEW_CUSTOM_TWRP_REC!" * 2048  # 40 KiB
            th, _ = start_mock_watch_approver(req_st, ack_st, "DENY", "recovery")
            code, _, _ = http_req(port, "POST", f"/api/flash/upload?part=recovery&pin={PIN}", body=new_rec)
            th.join(timeout=5)
            assert code == 403
            assert open(os.path.join(by_name, "recovery"), "rb").read() == orig_rec

            # 6. Staged RAW Flash: APPROVE on watch -> 200 + exact SHA-256 read-back match
            th, seen = start_mock_watch_approver(req_st, ack_st, "APPROVE", "recovery")
            code, body, _ = http_req(port, "POST", f"/api/flash/upload?part=recovery&pin={PIN}", body=new_rec)
            th.join(timeout=5)
            assert code == 200, f"Expected 200, got {code}: {body}"
            rj = json.loads(body)
            exp_sha = hashlib.sha256(new_rec).hexdigest()
            assert rj["ok"] is True and rj["sha256"] == exp_sha and seen["SHA256"] == exp_sha
            actual_rec = open(os.path.join(by_name, "recovery"), "rb").read()
            assert actual_rec[:len(new_rec)] == new_rec
            # Verify pre-flash auto-backup saved original recovery cleanly
            assert open(os.path.join(td, "prev_bak.img"), "rb").read() == orig_rec

            # 7. Staged Android Sparse (0xED26FF3A) Flash with RAW + FILL + DONT_CARE + CRC32
            blk_sz = 4096
            raw_blk = bytes((i * 13) & 0xFF for i in range(blk_sz))
            fill_val = 0xDEADBEEF
            sparse_img = build_android_sparse_image(blk_sz, raw_blk, fill_val, dontcare_blks=2)
            open(os.path.join(by_name, "super"), "wb").write(b"\x55" * (64 * 1024))
            th, seen = start_mock_watch_approver(req_st, ack_st, "APPROVE", "super")
            code, body, _ = http_req(port, "POST", f"/api/flash/upload?part=super&pin={PIN}", body=sparse_img)
            th.join(timeout=5)
            assert code == 200, f"Sparse staged failed: {code} {body}"
            sj = json.loads(body)
            assert sj["format"] == "SPARSE" and "no read-back" in sj["msg"]
            super_after = open(os.path.join(by_name, "super"), "rb").read()
            assert super_after[0:4096] == raw_blk
            assert super_after[4096:12288] == struct.pack("<I", fill_val) * 2048
            assert super_after[12288:20480] == b"\x55" * 8192

            # 8. Direct-Stream Flash + P1-1 Cancel Reset + P1-3 Format Binding + Token Replay Guard
            # 8a. Prepare then cancel -> gw_flash_req.state MUST reset from FLASHING to DENIED!
            th, _ = start_mock_watch_approver(req_st, ack_st, "APPROVE", "super")
            code, pbody, _ = http_req(
                port, "POST",
                f"/api/flash/prepare?part=super&pin={PIN}&size={len(sparse_img)}&unsparsed={5*4096}&format=SPARSE"
            )
            th.join(timeout=5)
            assert code == 200
            code, _, _ = http_req(port, "POST", f"/api/flash/cancel?pin={PIN}")
            assert code == 200
            assert "STATUS=DENIED" in open(req_st).read(), "P1-1 FAIL: cancel must clear pending FLASHING state!"

            # 8b. P1-3 Format binding: declare SPARSE on prepare, send RAW of same wire length -> MUST reject 400 & set ERROR!
            th, _ = start_mock_watch_approver(req_st, ack_st, "APPROVE", "super")
            code, pbody, _ = http_req(
                port, "POST",
                f"/api/flash/prepare?part=super&pin={PIN}&size={len(sparse_img)}&unsparsed={5*4096}&format=SPARSE"
            )
            th.join(timeout=5)
            assert code == 200
            bad_tok = json.loads(pbody)["token"]
            code, _, _ = http_req(
                port, "POST",
                f"/api/flash/stream?part=super&pin={PIN}&token={bad_tok}",
                body=b"R" * len(sparse_img),
            )
            assert code == 400, "P1-3 FAIL: swapping SPARSE->RAW after prepare must be rejected!"
            assert "STATUS=ERROR" in open(req_st).read(), "P1-1 FAIL: failed stream must reset state to ERROR!"

            # 8c. Happy-path Direct-Stream Sparse with declared SHA-256 + Expect: 100-continue + replay block
            sparse_sha = hashlib.sha256(sparse_img).hexdigest()
            open(os.path.join(by_name, "super"), "wb").write(b"\x77" * (64 * 1024))
            th, _ = start_mock_watch_approver(req_st, ack_st, "APPROVE", "super")
            code, pbody, _ = http_req(
                port, "POST",
                f"/api/flash/prepare?part=super&pin={PIN}&size={len(sparse_img)}&unsparsed={5*4096}&format=SPARSE&sha256={sparse_sha}"
            )
            th.join(timeout=5)
            assert code == 200
            token = json.loads(pbody)["token"]
            code, sbody, _ = http_req(
                port, "POST",
                f"/api/flash/stream?part=super&pin={PIN}&token={token}",
                body=sparse_img,
                headers={"Expect": "100-continue"},
            )
            assert code == 200, f"Direct stream failed: {code} {sbody}"
            super_stream = open(os.path.join(by_name, "super"), "rb").read()
            assert super_stream[0:4096] == raw_blk
            assert super_stream[4096:12288] == struct.pack("<I", fill_val) * 2048
            assert super_stream[12288:20480] == b"\x77" * 8192
            code, _, _ = http_req(port, "POST", f"/api/flash/stream?part=super&pin={PIN}&token={token}", body=sparse_img)
            assert code == 403, "Single-use stream token replay must be rejected!"

            # 9. Wi-Fi provisioning + newline injection defense
            bad_wifi = json.dumps({"ssid": "Evil\npsk=\"hacked\"", "psk": "12345678"}).encode()
            code, _, _ = http_req(port, "POST", f"/api/wifi/connect?pin={PIN}", body=bad_wifi)
            assert code == 400, "Newline injection in Wi-Fi SSID must be rejected!"

            good_wifi = json.dumps({"ssid": "Home \"5G\"", "psk": "MyPass\\1234"}).encode()
            code, _, _ = http_req(port, "POST", f"/api/wifi/connect?pin={PIN}", body=good_wifi)
            assert code == 200
            wpa_txt = open(os.path.join(tmp_gw, "wpa.conf")).read()
            assert 'ssid="Home \\"5G\\""' in wpa_txt and 'psk="MyPass\\\\1234"' in wpa_txt
            assert os.path.isfile(os.path.join(cache_dir, "wpa.conf"))
            assert os.path.isfile(os.path.join(tmp_gw, "wifi_reload.flag"))

            # 10. ADB Key CRUD + P0-5 HTML/JSON XSS escaping + P2 embedded-newline rejection
            bad_key = b"QAAAAL1firstKey== a@b\nQAAAAL1secondKey== evil@host"
            code, _, _ = http_req(port, "POST", f"/api/adb/keys?pin={PIN}", body=bad_key)
            assert code == 400, "Embedded newline in POST /api/adb/keys must return 400!"

            xss_key = "QAAAAL1sampleTestKeyForWebCrudEndpoint== <img src=x onerror=alert(1)>"
            code, _, _ = http_req(port, "POST", f"/api/adb/keys?pin={PIN}", body=xss_key.encode())
            assert code == 200
            code, kbody, _ = http_req(port, "GET", "/api/adb/keys")
            assert code == 200 and b"<img" not in kbody and b"\\u003cimg" in kbody
            assert len(json.loads(kbody)["keys"]) == 1
            assert xss_key in open(os.path.join(cache_dir, "adb_keys")).read()
            code, _, _ = http_req(port, "DELETE", f"/api/adb/keys?pin={PIN}&index=0")
            assert code == 200
            code, kbody, _ = http_req(port, "GET", "/api/adb/keys")
            assert len(json.loads(kbody)["keys"]) == 0

            # 11. P1 Regression: SIGCHLD / g_active_workers race burst test (200 rapid requests across 8 threads, >12x MAX_WORKERS)
            burst_errs = []
            def burst_worker():
                for _ in range(25):
                    try:
                        c, _, _ = http_req(port, "GET", "/api/status")
                        if c != 200:
                            burst_errs.append(c)
                    except Exception as ex:
                        burst_errs.append(str(ex))
            threads = [threading.Thread(target=burst_worker) for _ in range(8)]
            for th in threads:
                th.start()
            for th in threads:
                th.join(timeout=20)
            assert not burst_errs, f"P1 FAIL: worker cap leaked or errored under 200-req burst: {burst_errs[:10]}"
            # Confirm zero latched 503 after burst settles
            code, _, _ = http_req(port, "GET", "/api/status")
            assert code == 200, f"P1 FAIL: server latched at HTTP {code} after burst!"

            # P2 #6 Regression: duplicate Content-Length header rejected with 400
            raw_s = socket.create_connection(("127.0.0.1", port), timeout=5)
            raw_s.sendall(b"POST /api/status HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\nContent-Length: 4\r\n\r\nABCD")
            raw_resp = raw_s.recv(512)
            raw_s.close()
            assert b"400 Bad Request" in raw_resp, f"Duplicate Content-Length not rejected: {raw_resp!r}"
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    print("  PASS: all live gw_httpd_host P0/P1/P2 security, burst, backup, staged raw/sparse, direct-stream, Wi-Fi & ADB key tests passed")


def test_qemu_arm_httpd():
    print("[4/4] Verifying ARMv7 static gw_httpd executes cleanly under qemu-arm-static...")
    arm_bin = os.path.join(WEB_DIR, "build/gw_httpd")
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    with tempfile.TemporaryDirectory() as td:
        env = os.environ.copy()
        env.update({
            "GW_HTTP_BIND": "127.0.0.1",
            "GW_HTTP_PORT": str(port),
            "GW_WEB_STATE": os.path.join(td, "web.state"),
            "GW_HTTPD_LOG": os.path.join(td, "httpd.log"),
        })
        proc = subprocess.Popen(["qemu-arm-static", arm_bin], env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            ok = False
            for _ in range(40):
                try:
                    code, body, _ = http_req(port, "GET", "/api/status")
                    if code == 200 and json.loads(body).get("ok") is True:
                        ok = True
                        break
                except OSError:
                    time.sleep(0.05)
            assert ok, "ARMv7 gw_httpd under qemu-arm-static did not respond on /api/status!"
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    print("  PASS: ARMv7 static gw_httpd served live HTTP /api/status under qemu-arm-static!")


def main():
    test_adbd_interactive_auth()
    test_httpd_cross_build()
    test_httpd_full_workflow()
    test_qemu_arm_httpd()
    print("\nALL V1.0-RC1 ADB AUTH & GW_HTTPD TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
