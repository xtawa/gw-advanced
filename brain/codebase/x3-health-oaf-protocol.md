# X3 Health Sync (`GWOR`) & Screenshot Permission Protocol

## Watch-Side X3 Health Protobufs (`HeyHealthService`)
- `16129` (`Settings$HostSet`, `f3/b.java`): `f1..f4` = Four Rings goals (steps/cal/exercise/active hours), `f6` = OSA, `f8` = REM (controls `mBgTempEnabled`), `f18` = HR, `f22` = ALLSPO. (Old stub parsed wrong `McuSet` fields `f5/f7/f26`.)
- `1537->1538` (`SpO2$SpO2Item`, `M1/a.java:638-650`): `f2` and `f3` are 1-byte bit-packed `ByteString` (wire-type 2), NOT varints: `f2 = (sec<<2)|(type&3)`, `f3 = ((pct-69)<<3)|(rel&3)`.
- `2305->2306` (`HeartRate$HeartRateItem`, `M1/a.java:484`): offset `f1` is in **seconds** from minute-aligned `startTimestamp`, NOT minutes.
- Detail/stats fetchers: `16133->16134` (`McuAllSw`), `16137->16138`, `1543->1544` (`DailyOxygenStatsData`), `1835->1836` (`ActivityStatsPacket`), `2329->2330` (`HrStatDetail`). Four Rings persisted via backward-compatible `HealthStateV4Ext`.

## Phone-Side Health Sync (`wear:health` / `wear:health2` via `GWOR`)
- `7941`/`9907` (`cmd 135`) only sends Health Insight; BES2700 MCU directly answered phone sync CIDs `{10, 12, 47, 53, 61, 83, 85, 87, 121, 123, 198, 199, 218, 219, 229}` (100% disjoint from AP `P2/c.java`).
- `libbluetooth_shim.c` captures both `wear:health` and `wear:health2` (`oaf_profile_matches`), intercepts those 15 CIDs on BLE & RFCOMM, and forwards `GWOR` (`"GWOR" | cmd | chan | be16 len | payload`) over existing `@gw_oww251_dcc_events` to `dccservice_stub.cpp`, which answers via `GWDM`.
- Both sides buffer outbound OAF TX frames in bounded TTL queues (`gw_oaf_pending_queue_t` cap 16 in shim, `mOafTxRetryQueue` cap 32 in DCC) and drain on session/link open.

## Screenshot Permission Sync (`1114 / 1115 / 1113` <-> `cmd 142 / 106 / 100`)
- `HeySystemUI` shows "phone permission not enabled" when `phone_linkage_capacity==2` and `heytap_app_permission_device_screenshot_system_album != 1`.
- Phone pushes MCU permissions on DM `cmd 106`; `HeyDeviceCompanion` registers `cmd 100` (`PermissionInfoMessageHandler`). `libbluetooth_shim.c` rewrites `106 -> 100` (with recomputed OAF CRC16), queries `cmd 142` when DM opens, and mirrors payloads via `GWOR` to `dccservice_stub.cpp` for `/data/system/oww251_sys_permission.pb` persistence and `1114 -> 1113` replay. `1115` maps to DM `cmd 142`.
