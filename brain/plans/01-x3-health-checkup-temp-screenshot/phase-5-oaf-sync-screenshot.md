Back to [[plans/01-x3-health-checkup-temp-screenshot/overview]]

# Phase 5: Phone Health Sync (`GWOR` / `wear:health`) & Screenshot Permissions (`1114/1115/1113`)

## Goal
Enable end-to-end phone sync for Four Rings, HR, SpO2, Stress, and Wrist Temp, fix reliable OAF TX queuing on reconnect, and fix X3 screenshot permission sync (`1114/1115/1113` <-> `cmd 142/106/100`).

## Changes
- `porting/oppo-watch-x2-cn/shims/libbluetooth_shim.c`:
  - Extend `oaf_profile_matches` to also capture `wear:health2` and `wear:devicemanager2` alongside `wear:health` and `wear:devicemanager`.
  - Fix `shim_gatts_delete_service` to clear `g_aa15_oobe_session_id`/`g_aa15_oobe_conn_id`.
  - Add bounded per-channel `gw_oaf_pending_queue_t` (cap 16, TTL 300s): enqueue instead of dropping when no live session exists; flush automatically on `SC RSP (status=0)`.
  - On inbound BLE `0000aa15` & RFCOMM `wear:health`/`wear:health2` frames with MCU health-sync CIDs (`10, 12, 47, 53, 61, 83, 85, 87, 121, 123, 198, 199, 218, 229`), forward `GWOR` datagram to `@gw_oww251_dcc_events`.
  - On inbound `wear:devicemanager` `cmd 106` (BES2700 MCU permission push), rewrite `cmd 106 -> 100` (with recomputed OAF CRC16) for `HeyDeviceCompanion` AND send `GWOR` copy (for both `106` and non-empty `100`) to `dccservice_stub.cpp` for persistence. Auto-trigger `cmd 142` (`req app permission`) when DM session connects.
- `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp`:
  - Enlarge `@gw_oww251_dcc_events` RX buffer and dispatch `GWOR` packets to `handleInboundOafRequest()` returning real protobuf responses via `forwardDmPayloadToOafBridge()`.
  - Map `1115` (`4:91`) -> `wear:devicemanager` `cmd 142` (empty payload); handle `1114` (`4:90`) by replaying persisted `/data/system/oww251_sys_permission.pb` as `1113` (`4:89`) or requesting `cmd 142`.
  - Add bounded `mOafTxRetryQueue` (cap 32) so failed `forwardDmPayloadToOafBridge()` sends are retried instead of silently discarded.
- `tests/test_oww251_port.py` & native self-tests: add failing-first host C/C++ tests for `GWOR` health-sync CID round-trip, `cmd 106 -> 100` rewrite, `1114/1115/1113` <-> `cmd 142`, pending TX queue flush on reconnect, and `wear:health2` matching.

## Data Structures
- `GWOR` wire header: `4B "GWOR" | 1B cmdId | 1B channel | 2B BE payloadLen | payload`.
- `gw_oaf_pending_queue_t` (host-testable pure C queue in `libbluetooth_shim.c`).

## Verification
- Static: host `gcc` + `g++ -std=c++17 -Wall -Wextra -Werror` compile.
- Runtime: failing-first TDD tests -> passing `dccservice_stub --self-test`, `libbluetooth_shim` host test, full `pytest tests/test_oww251_port.py`, and `bash tests/run_all.sh`.
