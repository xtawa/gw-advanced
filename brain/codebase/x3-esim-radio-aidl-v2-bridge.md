# X3 A.318 eSIM & Telephony Radio V2 Bridge (SM-L705F)

## Root Causes Verified on Live SM-L705F Watch (OWW261_11_A.318)
1. **HeyLPA APDU transport**: `com.heytap.wearable.lpa` (`HeyLPA.apk`) uses `TelephonyApduService` (`TelephonyManager.iccOpenLogicalChannel` / `iccTransmitApduLogicalChannel` / `iccCloseLogicalChannel` / `getEid`) via `com.android.phone` (`RILJ`) — zero OMAPI dependency.
2. **SELinux enforcing denials (`permissive=0`)**:
   - `rild` (`u:r:rild:s0`) failed to add AIDL services (`status: -1`): `android.hardware.radio.{config,data,messaging,modem,network,sim,voice,sap}.*` fell back to `default_android_service` (not labeled in `plat_service_contexts`), and `vendor.samsung.hardware.radio.*` hit `hal_radio_service` `add` denial; `ISystemSuspend/default` hit `find` denial.
   - `(type rild)` is declared only in `/vendor/etc/selinux/vendor_sepolicy.cil:1798` and `(type hal_radio_service)` only in `/vendor/etc/selinux/plat_pub_versioned.cil:4622` (neither is in `plat_sepolicy.cil`; `mapping/202504.cil` bridges `hal_radio_service` via `roletype`/`typeattributeset`), whereas `hal_telephony_hwservice`, `hidl_base_hwservice`, `system_suspend_control_service`, `radio`, `servicemanager`, and `hwservicemanager` are declared in `plat_sepolicy.cil`.
   - Android 11 `init` checks `/system/etc/selinux/plat_sepolicy_and_mapping.sha256` = `sha256(plat_sepolicy.cil + mapping/202504.cil)`.
3. **HAL ABI gap**:
   - SM-L705F `/vendor/etc/vintf/manifest/vendor.samsung.hardware.radio_manifest_1_34.xml` exports only **AIDL Radio V2** (`IRadioConfig/default`, `IRadioSim/slot1`, `IRadioModem/slot1`, `IRadioNetwork/slot1`, `IRadioData/slot1`, `IRadioVoice/slot1`, `IRadioMessaging/slot1`, `ISap/slot1`).
   - Android 11 `RILJ` only binds HIDL `android.hardware.radio@1.4..1.0::IRadio/slot1` and `android.hardware.radio.config@1.1..1.0::IRadioConfig/default`.

## Implementation & Key Gotchas
- **Bridge service**: `porting/oppo-watch-x2-cn/hal_bridges/radio_bridge/radio14_bridge_service.cpp` + `radio_wire.h` + frozen V2 tables in `generated/radio_v2_transactions.h` (422/422 tx codes & 8/8 package hashes verified against SM-L705F `/vendor/lib/android.hardware.radio.*-V2-ndk.so`).
- **X3-only isolation**: Gated behind `--enable-radio` in `build_bridges.sh` and `generate_202504_bridge.py`; VINTF manifest `porting/oppo-watch-x3-cn/overlay_files/oww261_radio_bridge.xml` and `oww_radio_bridge` RC entry stay strictly in X3.
- **C++17 ABI & Clang 18+ (NDK r27)**:
  - Must link Android 11 `libc++.so` (`std::__1`) using `-nostdinc++ -nostdlib++` against pinned VNDK v30 headers (`981aa5282109c68469dadb6cae80a1cf53a58fab`), never NDK `libc++_shared.so` / `std::__ndk1`.
  - AOSP VNDK30 `hidl/HidlSupport.h:951` has an unqualified `toString(SIZE1)` inside `namespace android::hardware::details` shadowed by `details::toString(const_accessor)` in Clang 18+; keep the `android::hardware::details::toString(size_t)` shim before HIDL includes.
  - All `AIBinder_Class_define` calls must be function-local `static AIBinder_Class*` (enforced by `test_aidl_binder_class_lifecycle_and_safety_invariants`).
- **Wire & lifecycle invariants**:
  - `build_radio_bridge.sh` uses bash here-strings (`grep -q ... <<< "$ELF_SYMS"`) under `set -o pipefail` to avoid SIGPIPE (exit 141) on large symbol dumps.
  - `ParcelableReader` enforces nested `parentEnd` bounds without `AParcel_getDataSize()`.
  - `portIndexToHalPortId` applies AOSP `PortUtils` MEP-A1/A2 (`+1`) vs NONE/MEP-B (`+0`).
  - `tryConnectDomain` validates `Connecting` ownership + `AIBinder_isAlive` under `ep.lock` before publishing `Ready` (preventing death-during-registration resurrection), holds `connectingRemote` so `sendAidlAck` works during `Connecting`, and `CoreLifetime` drains in-flight binder/death callbacks before teardown.
  - `RequestTracker::takeExpired(now, &orphanOpens_)` atomically transfers timed-out `iccOpenLogicalChannel` requests to `OrphanOpenTracker` so late opens (and malformed SELECT responses after a valid channel ID) are closed on the same SIM generation without leaking UICC channels.
