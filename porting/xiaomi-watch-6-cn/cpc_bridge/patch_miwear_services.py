#!/usr/bin/env python3
"""
Surgically patches Xiaomi Watch 6 (lingxi, HyperOS 4.0) /system_ext/framework/miwear-services.jar
for standalone operation on Samsung Galaxy Watch Ultra (SM-L705F) without a physical Vela MCU:

  1. MiWearManagerService.isCpcReadyInternal():
       Returns true when MiwearCPCBridge.isEnabled(), otherwise falls back to CpcRemote.
  2. MiWearManagerService.bindCpcService():
       Binds in-process MiwearCPCBridge.getService() directly when enabled, calls
       notifyCpcReady(), and registers MiWearManagerService$4 callback.
  3. UpdateEngineClient.retryBind():
       No-op return-void to stop the 5-second endless update_engine retry loop while
       preserving lingxi HyperOS 4.0's exact constructor & UpdateEngineProxyListener ABI.
  4. ThermalManagerServiceImpl.startMiuiThermalManager(Context):
       Stores this.mContext = p1 and returns early so Qualcomm NTC thermal_zone8/9/10
       reads cannot trigger false thermal shutdowns on Exynos W1000.
  5. MountErrorAlertService.onStart() & onBootPhase(int):
       No-op return-void so missing /mnt/product/mcu rpmsgfs never displays error dialogs.
  6. Merges open-source cpc_bridge.dex as the next classesN.dex inside miwear-services.jar.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import tempfile
import zipfile


def run(cmd: list[str]) -> str:
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"Command failed ({res.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    return res.stdout


def replace_method(smali_text: str, method_sig: str, new_body: str, label: str) -> str:
    pattern = re.compile(
        rf"^(\.method[^\n]* {re.escape(method_sig)})\n(.*?)^\.end method",
        re.M | re.S,
    )
    matches = list(pattern.finditer(smali_text))
    if len(matches) != 1:
        raise RuntimeError(f"[{label}] Expected 1 match for {method_sig}, found {len(matches)}")
    m = matches[0]
    replacement = f"{m.group(1)}\n{new_body.strip()}\n.end method"
    return smali_text[: m.start()] + replacement + smali_text[m.end() :]


def patch_miwear_manager_service(smali: str) -> str:
    # 1. isCpcReadyInternal()Z -> true if MiwearCPCBridge.isEnabled()
    is_ready_body = """\
    .registers 2

    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z
    move-result v0
    if-eqz v0, :cond_stock
    const/4 v0, 0x1
    return v0

    :cond_stock
    const-string v0, "ap"
    invoke-static {v0}, Landroid/os/CpcRemote;->checkRemote(Ljava/lang/String;)Z
    move-result v0
    return v0
"""
    smali = replace_method(smali, "isCpcReadyInternal()Z", is_ready_body, "MiWearManagerService")

    # 2. bindCpcService()V -> inject in-process MiwearCPCBridge fast path right BEFORE
    #    stock `:try_start_2c` (outside stock `.catch Exception` so ART lock verification
    #    sees clean nested try/catchall matching d8 bytecode, and attachCallback BEFORE
    #    notifyCpcReady so upstream listeners immediately receive messages).
    marker = "    :try_start_2c\n"
    idx = smali.find(marker)
    if idx < 0:
        raise RuntimeError("[MiWearManagerService] Could not locate :try_start_2c in bindCpcService")
    bridge_hook = """\
    :try_start_bridge_outer
    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z
    move-result v0
    if-eqz v0, :cond_real_cpc

    iget-object v1, p0, Lcom/miwear/server/MiWearManagerService;->mLock:Ljava/lang/Object;
    monitor-enter v1
    :try_end_bridge_outer
    .catch Ljava/lang/Exception; {:try_start_bridge_outer .. :try_end_bridge_outer} :catch_88

    :try_start_bridge
    const/4 v2, 0x0
    iput-boolean v2, p0, Lcom/miwear/server/MiWearManagerService;->mGetCpcServiceStart:Z
    iget-object v0, p0, Lcom/miwear/server/MiWearManagerService;->mRetryConnectStrategy:Lcom/miwear/server/MiWearManagerService$RetryConnectStrategy;
    invoke-virtual {v0}, Lcom/miwear/server/MiWearManagerService$RetryConnectStrategy;->reset()V
    iput v2, p0, Lcom/miwear/server/MiWearManagerService;->mRetryCount:I
    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->getService()Lcom/xiaomi/miwear/service/IMiWearService;
    move-result-object v0
    iput-object v0, p0, Lcom/miwear/server/MiWearManagerService;->mMiWearService:Lcom/xiaomi/miwear/service/IMiWearService;
    new-instance v3, Lcom/miwear/server/MiWearManagerService$4;
    invoke-direct {v3, p0}, Lcom/miwear/server/MiWearManagerService$4;-><init>(Lcom/miwear/server/MiWearManagerService;)V
    invoke-interface {v0, v3}, Lcom/xiaomi/miwear/service/IMiWearService;->attachCallback(Lcom/xiaomi/miwear/service/IMiWearServiceCallback;)V
    invoke-direct {p0}, Lcom/miwear/server/MiWearManagerService;->notifyCpcReady()V
    const-string v3, "MiWearManagerService"
    const-string v4, "Bound in-process MiwearCPCBridge successfully"
    invoke-static {v3, v4}, Landroid/util/Log;->i(Ljava/lang/String;Ljava/lang/String;)I
    monitor-exit v1
    return-void

    :catchall_bridge
    move-exception v0
    monitor-exit v1
    :try_end_bridge
    .catchall {:try_start_bridge .. :try_end_bridge} :catchall_bridge

    :try_start_bridge_rethrow
    throw v0
    :try_end_bridge_rethrow
    .catch Ljava/lang/Exception; {:try_start_bridge_rethrow .. :try_end_bridge_rethrow} :catch_88

    :cond_real_cpc
"""
    smali = smali[:idx] + bridge_hook + smali[idx:]

    # 3. addCpcRemoteCallback()V -> skip CpcRemote.addRemoteCallback when bridge is enabled
    #    (avoids cpcmanager SELinux AVC & RpcSession errors when no physical MCU exists)
    add_cb_body = """\
    .registers 2

    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z
    move-result v0
    if-eqz v0, :cond_stock_cb
    return-void

    :cond_stock_cb
    new-instance v0, Lcom/miwear/server/MiWearManagerService$6;
    invoke-direct {v0, p0}, Lcom/miwear/server/MiWearManagerService$6;-><init>(Lcom/miwear/server/MiWearManagerService;)V
    invoke-static {v0}, Landroid/os/CpcRemote;->addRemoteCallback(Ljava/lang/Runnable;)V
    return-void
"""
    smali = replace_method(smali, "addCpcRemoteCallback()V", add_cb_body, "MiWearManagerService")
    return smali


def patch_miwear_manager_service_runnable5(smali: str) -> str:
    """Short-circuit MiWearManagerService$5.run() 5s CpcRemote.checkRemote polling loop."""
    if "Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z" in smali:
        return smali
    pattern = re.compile(
        r'(    const-string v0, "ap"\s+'
        r'invoke-static \{v0\}, Landroid/os/CpcRemote;->checkRemote\(Ljava/lang/String;\)Z\s+'
        r'move-result v0\s+'
        r'if-eqz v0, :cond_20\n)'
    )
    matches = list(pattern.finditer(smali))
    if len(matches) != 1:
        raise RuntimeError(
            f"[MiWearManagerService$5] Expected 1 CpcRemote.checkRemote block, found {len(matches)}"
        )
    m = matches[0]
    replacement = (
        "    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z\n\n"
        "    move-result v0\n\n"
        "    if-nez v0, :cond_bridge_ready\n\n"
        + m.group(1)
        + "\n    :cond_bridge_ready\n"
    )
    return smali[: m.start()] + replacement + smali[m.end() :]


def patch_update_engine_client(smali: str) -> str:
    noop = """\
    .registers 5
    return-void
"""
    return replace_method(smali, "retryBind()V", noop, "UpdateEngineClient")


def patch_thermal_manager(smali: str) -> str:
    safe_init = """\
    .registers 8
    iput-object p1, p0, Lcom/android/server/power/ThermalManagerServiceImpl;->mContext:Landroid/content/Context;
    const-string v0, "ThermalManagerServiceImpl"
    const-string v1, "Xiaomi Qualcomm NTC thermal daemon bypassed on Exynos W1000 (Android/kernel thermal active)"
    invoke-static {v0, v1}, Landroid/util/Slog;->i(Ljava/lang/String;Ljava/lang/String;)I
    return-void
"""
    return replace_method(
        smali,
        "startMiuiThermalManager(Landroid/content/Context;)V",
        safe_init,
        "ThermalManagerServiceImpl",
    )


def patch_mount_error_alert(smali: str) -> str:
    noop_void = """\
    .registers 2
    return-void
"""
    noop_int = """\
    .registers 3
    return-void
"""
    smali = replace_method(smali, "onStart()V", noop_void, "MountErrorAlertService.onStart")
    smali = replace_method(smali, "onBootPhase(I)V", noop_int, "MountErrorAlertService.onBootPhase")
    return smali


def patch_media_offload_service(smali: str) -> str:
    """Bypass MediaOffloadService CpcRemote.addRemoteCallback + nativeStart on virtual CPC.

    Eliminates libcpc_extension_jni.xiaomi.so's infinite 1 Hz /sys/class/rpmsg_ping_class/
    rpmsg-ping-ap poll thread and MediaOffloadNative ret=-22 errors without touching
    ART bootclasspath cpc-extension.jar.
    """
    if "Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z" in smali:
        return smali
    pattern = re.compile(
        r"(    iget-object v2, p0, Lcom/android/server/media/MediaOffloadService;->mRemoteCallback:Ljava/lang/Runnable;\s+"
        r"invoke-static \{v2\}, Landroid/os/CpcRemote;->addRemoteCallback\(Ljava/lang/Runnable;\)V)"
    )
    matches = list(pattern.finditer(smali))
    if len(matches) != 1:
        raise RuntimeError(
            f"[MediaOffloadService] Expected 1 CpcRemote.addRemoteCallback call, found {len(matches)}"
        )
    if "    :goto_55\n" not in smali:
        raise RuntimeError("[MediaOffloadService] Could not locate :goto_55 after nativeStart")
    m = matches[0]
    guard = (
        "    invoke-static {}, Lcom/miwear/server/MiwearCPCBridge;->isEnabled()Z\n\n"
        "    move-result v2\n\n"
        "    if-eqz v2, :cond_stock_media_offload\n\n"
        "    goto :goto_55\n\n"
        "    :cond_stock_media_offload\n"
    )
    return smali[: m.start()] + guard + m.group(1) + smali[m.end() :]


TARGETS = {
    "com/miwear/server/MiWearManagerService.smali": patch_miwear_manager_service,
    "com/miwear/server/MiWearManagerService$5.smali": patch_miwear_manager_service_runnable5,
    "com/android/server/media/MediaOffloadService.smali": patch_media_offload_service,
    "com/miwear/server/ota/UpdateEngineClient.smali": patch_update_engine_client,
    "com/android/server/power/ThermalManagerServiceImpl.smali": patch_thermal_manager,
    "com/miwear/server/mount/MountErrorAlertService.smali": patch_mount_error_alert,
}


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--in-jar", required=True, help="Stock lingxi miwear-services.jar")
    ap.add_argument("--cpc-dex", required=True, help="Compiled open-source cpc_bridge.dex")
    ap.add_argument("--out-jar", required=True, help="Output patched miwear-services.jar")
    ap.add_argument("--baksmali-jar", required=True)
    ap.add_argument("--smali-jar", required=True)
    ap.add_argument("--dexdump", default="/opt/android-sdk/build-tools/35.0.0/dexdump")
    ap.add_argument("--zipalign", default="/opt/android-sdk/build-tools/35.0.0/zipalign")
    args = ap.parse_args()

    os.makedirs(os.path.dirname(os.path.abspath(args.out_jar)), exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="patch_mws_") as tmp:
        with zipfile.ZipFile(args.in_jar, "r") as zin:
            entries = {info.filename: (info, zin.read(info.filename)) for info in zin.infolist()}

        dex_names = sorted(
            [n for n in entries if re.fullmatch(r"classes\d*\.dex", n)],
            key=lambda n: 1 if n == "classes.dex" else int(n[len("classes") : -len(".dex")]),
        )
        if not dex_names:
            raise RuntimeError("No classes*.dex found inside input jar")

        patched_targets: set[str] = set()
        new_dex_bytes: dict[str, bytes] = {}

        for dex_name in dex_names:
            dex_path = os.path.join(tmp, dex_name)
            with open(dex_path, "wb") as fp:
                fp.write(entries[dex_name][1])
            smali_dir = os.path.join(tmp, dex_name + "_smali")
            run(["java", "-jar", args.baksmali_jar, "d", "-a", "34", "-o", smali_dir, dex_path])

            modified_this_dex = False
            for rel_smali, patch_fn in TARGETS.items():
                full = os.path.join(smali_dir, rel_smali)
                if os.path.exists(full):
                    with open(full, "r", encoding="utf-8") as fp:
                        orig = fp.read()
                    updated = patch_fn(orig)
                    with open(full, "w", encoding="utf-8") as fp:
                        fp.write(updated)
                    patched_targets.add(rel_smali)
                    modified_this_dex = True
                    print(f"[patch_miwear_services] Patched {dex_name} :: {rel_smali}")

            if modified_this_dex:
                rebuilt = os.path.join(tmp, dex_name + ".rebuilt")
                run(["java", "-jar", args.smali_jar, "a", "-a", "34", "-o", rebuilt, smali_dir])
                with open(rebuilt, "rb") as fp:
                    new_dex_bytes[dex_name] = fp.read()
            else:
                new_dex_bytes[dex_name] = entries[dex_name][1]

        missing = set(TARGETS.keys()) - patched_targets
        if missing:
            raise RuntimeError(f"Failed to locate required smali targets: {sorted(missing)}")

        next_idx = len(dex_names) + 1
        bridge_dex_name = f"classes{next_idx}.dex"
        with open(args.cpc_dex, "rb") as fp:
            bridge_bytes = fp.read()

        # Write output JAR (uncompressed STORED for DEX files — required by ART!)
        unaligned_jar = os.path.join(tmp, "miwear-services-unaligned.jar")
        with zipfile.ZipFile(unaligned_jar, "w") as zout:
            for name, (info, raw) in entries.items():
                if name in new_dex_bytes:
                    zi = zipfile.ZipInfo(name, date_time=(2025, 1, 1, 0, 0, 0))
                    zi.compress_type = zipfile.ZIP_STORED
                    zout.writestr(zi, new_dex_bytes[name])
                else:
                    zi = zipfile.ZipInfo(name, date_time=(2025, 1, 1, 0, 0, 0))
                    zi.compress_type = info.compress_type
                    zout.writestr(zi, raw)

            zi_bridge = zipfile.ZipInfo(bridge_dex_name, date_time=(2025, 1, 1, 0, 0, 0))
            zi_bridge.compress_type = zipfile.ZIP_STORED
            zout.writestr(zi_bridge, bridge_bytes)

        if os.path.exists(args.zipalign):
            run([args.zipalign, "-f", "4", unaligned_jar, args.out_jar])
            run([args.zipalign, "-c", "4", args.out_jar])
        else:
            shutil.copy2(unaligned_jar, args.out_jar)

        print(f"[patch_miwear_services] Merged {bridge_dex_name} ({len(bridge_bytes)} bytes) -> {args.out_jar}")

        # Verify every DEX in output JAR parses cleanly via dexdump
        if os.path.exists(args.dexdump):
            with zipfile.ZipFile(args.out_jar, "r") as zchk:
                for n in zchk.namelist():
                    if n.endswith(".dex"):
                        chk_p = os.path.join(tmp, "chk_" + n)
                        with open(chk_p, "wb") as fp:
                            fp.write(zchk.read(n))
                        out = run([args.dexdump, "-f", chk_p])
                        if "DEX file" not in out:
                            raise RuntimeError(f"dexdump sanity check failed on {n}")
            print(f"[patch_miwear_services] Verified all {next_idx} DEX files via dexdump: OK")


if __name__ == "__main__":
    main()
