# Phase 6: BT ANCS / OAF Link State Separation, X3 DM_WORK_MODE(35) & Android RFCOMM Hardening

## Goal

Fix false iOS `ancs_connect=1` / `link_service_device_connection_state=1` reporting, stop Android RFCOMM from polluting iOS ANCS settings, fix X3 A.318 6-field `DM_WORK_MODE(35)` parsing/reply, eliminate BLE-to-RFCOMM connectable adv collision, and add logging + recovery for shadow `a49ebb15` RFCOMM listener failures.

## Verified Ground Truth (X3 A.318 APKs + `m55c0.bin` + `m55c1.bin`)

- **Apple ANCS**: ZERO AP-side ANCS GATT client (`7905F431`/`9FBF120D`/`69D1D8F3`/`22EAC6E9`) exists in all 20 X3 A.318 APKs. Apple ANCS ran exclusively on BES2700 `m55c1.bin` (`0x63da3e..0x63daed`), relaying to `HeySystemUI` via MCU `classId=25`. Separating fake ANCS state from OAF link state fixes connection/adv corruption, while true iOS notification delivery requires a dedicated BLE GATT ANCS client (explicitly documented as out-of-scope follow-up).
- **KSC (`389/390`, `391/392`)**: Verified SAFE. `KscManager.java:279-330` gates Room DB save on MCU `{0x08, 0x01}` and `loadKsc()` reads exclusively from local Room DB `KscDatabase`.
- **`wear:oobe` cmd `10` & 5B `mChannel` prefix**: Both verified byte-for-byte identical on X3 A.318 (`CapabilitySynData`, `AbsMessageHandler.g()` used ONLY by cmds `{7, 8, 35, 166}`).
- **X3 `DM_WORK_MODE(35)` (`m55c0.bin` nanopb `0x1071cf84`)**: 6 fields — `f1=work_mode (1)`, `f2=req_seq (echo)`, `f3=1 (const)`, `f4=phone_type (1=Android, 2=iOS, echo)`, `f5=pairing_seq (1=primary, 2=secondary, echo)`, `f6=bytes[6] MAC (echo)`. Current `is_pure_varint_dm_work_mode_req` rejects `len > 12` or wire-type 2 (`f6`), leaking cmd `35` into `PeerDeviceInfoHandler`!
- **False ANCS & RFCOMM pollution**:
  - `libbluetooth_shim.c:1779`: fired `*out_ancs_notify = 1` on `SC REQ (0x01)` before `SC RSP (0x02, status=0)`.
  - `libbluetooth_shim.c:5007`: set `g_rfcomm_ancs_active = 1` on Android RFCOMM -> wrote `ancs_connect=1` & `primary_device_ios_bt_address` with Android MAC + broadcast iOS `7216`.
  - `libbluetooth_shim.c:2802,5418`: never cleared `g_aa15_ancs_has_ble` / `g_rfcomm_has_bt` on disconnect.
  - `libbluetooth_shim.c:2774,2830`: BLE disconnect restarted `0000bb15` connectable adv even when RFCOMM OAF was live.
  - `libbluetooth_shim.c:5715,5776`: shadow `a49ebb15` RFCOMM listener failed silently with zero retry/recovery.
  - `dccservice_stub.cpp:2966,3061,5616`: conflated `ancs_connect` & `link_service_device_connection_state`, wrote BLE RPA into `primary_device_ios_bt_address`, and periodically re-overwrote both every 5s/120s.

## Changes

1. `porting/oppo-watch-x2-cn/shims/libbluetooth_shim.c`:
   - Add `GW_DCC_EVENT_TYPE_OAF_LINK = 4` (separate from `GW_DCC_EVENT_TYPE_ANCS = 1`). Emit `OAF_LINK` ONLY on accepted `SC RSP (0x02, status=0)` (both BLE and RFCOMM), NEVER on `SC REQ (0x01)`. Never emit `ANCS` from Android RFCOMM.
   - Clear `g_aa15_ancs_has_ble` / `g_rfcomm_has_bt` on disconnect.
   - Suppress `a319_bb15` BLE connectable adv re-arm when RFCOMM OAF link is active (`!g_rfcomm_oaf_active`).
   - Update `is_dm_work_mode_req` + `build_dm_work_mode_reply` to parse & echo X3 6-field `DM_WORK_MODE(35)` (`f1=1, f2=echo, f3=1, f4=echo, f5=echo, f6=echo bytes[6]`) while remaining backward-compatible with 2-3 field X2 requests.
   - Log shadow `a49ebb15` listen/accept failures (`ALOGW`) and retry creating `shadow_bb_fd` with backoff in `oaf_rfcomm_accept_mux_thread`.
2. `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp`:
   - Handle `kDccEventTypeOafLink (4)` separately from `kDccEventTypeAncs (1)`: update `link_service_device_connection_state` and `multiple_link_primary_address` cleanly WITHOUT fabricating `ancs_connect=1` or broadcasting iOS `7216` on Android; never overwrite `primary_device_ios_bt_address` with BLE RPA or when `phone_linkage_capacity != "2"`.
   - Stop `syncLiveOafState` (`L5616`) from periodically overwriting `ancs_connect` or re-broadcasting `7216` when no real ANCS session exists.
3. `tests/test_oww251_port.py`:
   - Host C/C++ TDD tests verifying: (a) X3 6-field `DM_WORK_MODE(35)` decode/reply vs `PeerDeviceInfo` non-match; (b) `SC REQ` does NOT trigger link/ANCS notification while `SC RSP status=0` triggers `OAF_LINK` (not `ANCS`); (c) Android RFCOMM never sets `ancs_connect=1` or `primary_device_ios_bt_address`; (d) BLE disconnect suppresses `bb15` adv when RFCOMM active; (e) `dccservice_stub` `OAF_LINK` vs `ANCS` separation.

## Done Criteria

- All new Phase 6 host C/C++ tests fail before fix and pass after fix.
- Existing `dccservice_stub --self-test` and full `pytest tests/test_oww251_port.py` pass with zero regressions.
