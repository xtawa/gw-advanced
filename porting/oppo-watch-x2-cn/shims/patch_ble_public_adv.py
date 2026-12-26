#!/usr/bin/env python3
"""
Patch AOSP 11 ARM32 Fluoride (libbluetoot0.so) so BLE advertising uses the
controller's Public BD_ADDR instead of generating a Resolvable Private Address
(RPA), matching OPPO Watch X2's BES2700 MCU BLE advertising behavior.

Verified disassembly of AOSP 11 libbluetoot0.so (arm32 Thumb-2):
  1. BleAdvertisingManagerImpl::RegisterAdvertiser (vaddr 0x1dc754, file 0x1db754):
       bl BTM_BleLocalPrivacyEnabled  (bytes: fc f7 fa ff)
       cbz r0, 0x1dc7a2               (public BD_ADDR path: own_address_type=0,
                                       own_address=controller->get_address())
  2. BleAdvertisingManagerImpl::OnAdvertisingSetTerminated (vaddr 0x1dd950, file 0x1dc950):
       bl BTM_BleLocalPrivacyEnabled  (bytes: fb f7 fc fe)
       cmp r0, #0 -> skips overriding conn local address with RPA
  3. btm_ble_refresh_local_resolvable_private_addr (vaddr 0x1d4c6c, file 0x1d3c6c):
       memcmp(local_rpa, RawAddress::kEmpty, 6)
       cbz r0, 0x1d4c94               (bytes: 90 b1 -> stale private_addr with
                                       conn_addr_type=BLE_ADDR_RANDOM!)
     When the controller accepts an incoming BLE connection on our Public
     BD_ADDR (Own_Address_Type=0), HCI_LE_ENHANCED_CONNECTION_COMPLETE reports
     local_rpa = 00:00:00:00:00:00 (BT Core Spec Vol 4 Part E 7.7.65.10).
     Redirecting `cbz r0, 0x1d4c94` (90 b1) -> `cbz r0, 0x1d4c78` (20 b1) jumps
     to the existing Public BD_ADDR path (p_acl->conn_addr_type=BLE_ADDR_PUBLIC,
     p_acl->conn_addr=*controller->get_address()), so SMP LE Secure Connections
     f5/f6 DHKey Check uses the real Public BD_ADDR matching the peer phone
     while preserving RPA handling whenever local_rpa is non-zero.
"""

import pathlib
import sys

PATCHES = (
    # (file_offset, expected_orig_bytes, replacement_bytes, description)
    (0x1DB754, bytes.fromhex("fcf7faff"), bytes.fromhex("002000bf"),
     "BleAdvertisingManagerImpl::RegisterAdvertiser -> BLE_ADDR_PUBLIC"),
    (0x1DC950, bytes.fromhex("fbf7fcfe"), bytes.fromhex("002000bf"),
     "BleAdvertisingManagerImpl::OnAdvertisingSetTerminated -> keep Public BD_ADDR"),
    (0x1D3C6C, bytes.fromhex("90b1"), bytes.fromhex("20b1"),
     "btm_ble_refresh_local_resolvable_private_addr -> BLE_ADDR_PUBLIC when local_rpa is empty (fixes SMP DHKey Check)"),
)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <path/to/libbluetoot0.so>", file=sys.stderr)
        return 2

    target = pathlib.Path(sys.argv[1])
    data = bytearray(target.read_bytes())

    for off, orig, repl, desc in PATCHES:
        if off + len(orig) > len(data):
            print(f"[ERROR] {target}: offset 0x{off:x} out of bounds ({len(data)} B)", file=sys.stderr)
            return 1
        cur = bytes(data[off : off + len(orig)])
        if cur == repl:
            print(f"[INFO] Already patched @ 0x{off:x}: {desc}")
            continue
        if cur != orig:
            print(
                f"[ERROR] {target}: unexpected bytes @ 0x{off:x}: got {cur.hex()}, "
                f"expected {orig.hex()} ({desc})",
                file=sys.stderr,
            )
            return 1
        data[off : off + len(repl)] = repl
        print(f"[PASS] Patched 0x{off:x} ({orig.hex()} -> {repl.hex()}): {desc}")

    target.write_bytes(data)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
