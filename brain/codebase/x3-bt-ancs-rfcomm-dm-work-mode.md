# X3 Bluetooth ANCS, OAF Link Separation, `DM_WORK_MODE(35)` & RFCOMM

## Apple ANCS Architectural Boundary
- Zero AP-side Apple ANCS GATT client (`7905F431`/`9FBF120D`/`69D1D8F3`/`22EAC6E9`) exists in all 20 stock X3 A.318 APKs; ANCS lived 100% on BES2700 `m55c1.bin` (`0x63da3e..0x63daed` -> MCU `classId=25`).
- True iOS notification delivery requires implementing a dedicated BLE GATT ANCS client (follow-up feature, never faked via OAF state).

## `OAF_LINK(4)` vs `ANCS(1)` Separation
- `libbluetooth_shim.c` must ONLY emit `GWEV type=4` (`GW_DCC_EVENT_TYPE_OAF_LINK`, val bit0=connected, bit1=is_rfcomm) on **accepted `SC RSP (0x02, status=0x00)`**, NEVER on `SC REQ (0x01)` or rejected `SC RSP`, and NEVER emit fake `ANCS(1)` from BLE OAF or Android RFCOMM.
- Clear `g_aa15_ancs_has_ble` on BLE disconnect and `g_rfcomm_has_bt` on RFCOMM disconnect; clear `g_aa15_oobe_session_id` in `shim_gatts_delete_service`.
- `dccservice_stub.cpp`: `onOafLinkStateEvent` updates only `system:link_service_device_connection_state` (and empty `multiple_link_primary_address`), never fabricating `global:ancs_connect=1`, never writing Android MAC / BLE RPA into `primary_device_ios_bt_address`, and never spamming `7216` when `!hasSeenAncsEvent()`.

## X3 `DM_WORK_MODE(35)`, KSC & Android RFCOMM Hardening
- X3 A.318 `DM_WORK_MODE(35)` (`m55c0.bin` nanopb `0x1071cf84`): 6 fields — `f1=work_mode(1)`, `f2=req_seq` (echo), `f3=1` (**constant**, not incrementing), `f4=phone_type` (`1=Android, 2=iOS`, echo), `f5=pairing_seq` (`1=primary, 2=secondary`, echo), `f6=bytes[6]` MAC (echo). Distinguished from `PeerDeviceInfo(35)` because `PeerDeviceInfo` uses wire-type 2 string in `f1`.
- KSC (`389/390`, `391/392`) is verified SAFE: `HeyAccessory` `KscManager.java:279-330` persists and reads exclusively from local Room DB `KscDatabase` after MCU `{0x08, 0x01}` ACK.
- Android BLE->RFCOMM handoff: suppress `0000bb15` connectable BLE adv on BLE disconnect while `g_rfcomm_ancs_active` is live; log `ALOGW` and retry shadow `a49ebb15` RFCOMM listener up to 5 times in `oaf_rfcomm_accept_mux_thread`.
