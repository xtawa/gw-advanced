#!/usr/bin/env python3
"""
Surgically patch Xiaomi Watch 6 CN (lingxi, HyperOS 4.0 / Android 15 SDK 35)
`/system/framework/services.jar` for SM-L705F (Android 16 / SDK 36 vendor).

Why:
  SM-L705F ships 2 native-only vendor HAL APEXes compiled with minSdkVersion=36:
    - /vendor/apex/com.android.hardware.cas.lazy.apex
    - /vendor/apex/com.android.hardware.thermal.exynos.v1.apex
  Both contain 0 APKs / 0 javalibs / 0 overlays and are ALREADY mounted and
  activated cleanly by native `apexd` (IThermal/default runs normally).
  However, Android 15 PackageManagerService (`InstallPackageHelper.scanApexPackages`
  in `classes2.dex`) converts `PackageManagerException: Requires newer sdk version #36`
  into a fatal `IllegalStateException`, crash-looping `system_server` before boot.

Fix:
  In `InstallPackageHelper.scanApexPackages`, catch `PackageManagerException` for
  `/vendor/apex/` and `/odm/apex/` modules whose message contains
  `"Requires newer sdk version"`, log `Slog.w("PackageManager", ...)`, and skip
  without clobbering `v0` (`this`). Preserves strict SDK checks for all system
  APEXes and regular APKs. Repacks `services.jar` with uncompressed DEXs and
  4-byte `zipalign`.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

TARGET_CLASS = "com/android/server/pm/InstallPackageHelper.smali"

OLD_THROW_SNIPPET = """\
    :cond_d7
    instance-of v0, v1, Lcom/android/server/pm/PackageManagerException;

    if-eqz v0, :cond_f6

    .line 3614
    new-instance v0, Ljava/lang/IllegalStateException;"""

NEW_THROW_SNIPPET = """\
    :cond_d7
    instance-of v2, v1, Lcom/android/server/pm/PackageManagerException;

    if-eqz v2, :cond_f6

    iget-object v2, v13, Landroid/apex/ApexInfo;->modulePath:Ljava/lang/String;

    if-eqz v2, :cond_gw_throw_pme

    const-string v3, "/vendor/apex/"

    invoke-virtual {v2, v3}, Ljava/lang/String;->startsWith(Ljava/lang/String;)Z

    move-result v3

    if-nez v3, :cond_gw_check_sdk

    const-string v3, "/odm/apex/"

    invoke-virtual {v2, v3}, Ljava/lang/String;->startsWith(Ljava/lang/String;)Z

    move-result v3

    if-eqz v3, :cond_gw_throw_pme

    :cond_gw_check_sdk
    invoke-virtual {v1}, Ljava/lang/Throwable;->getMessage()Ljava/lang/String;

    move-result-object v3

    if-eqz v3, :cond_gw_throw_pme

    const-string v4, "Requires newer sdk version"

    invoke-virtual {v3, v4}, Ljava/lang/String;->contains(Ljava/lang/CharSequence;)Z

    move-result v4

    if-eqz v4, :cond_gw_throw_pme

    const-string v4, "PackageManager"

    new-instance v5, Ljava/lang/StringBuilder;

    invoke-direct {v5}, Ljava/lang/StringBuilder;-><init>()V

    const-string v6, "Skipping vendor/odm APEX on SDK 35: "

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    move-result-object v5

    invoke-virtual {v5, v2}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    move-result-object v5

    const-string v6, " ("

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    move-result-object v5

    invoke-virtual {v5, v3}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    move-result-object v5

    const-string v6, ")"

    invoke-virtual {v5, v6}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    move-result-object v5

    invoke-virtual {v5}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;

    move-result-object v5

    invoke-static {v4, v5}, Landroid/util/Slog;->w(Ljava/lang/String;Ljava/lang/String;)I

    add-int/lit8 v11, v11, 0x1

    goto :goto_5a

    :cond_gw_throw_pme
    .line 3614
    new-instance v0, Ljava/lang/IllegalStateException;"""


def patch_install_package_helper(smali_txt: str) -> str:
    """Patch scanApexPackages inside InstallPackageHelper.smali."""
    m_start = smali_txt.find(".method public scanApexPackages(")
    if m_start == -1:
        raise RuntimeError("Could not find scanApexPackages method in InstallPackageHelper.smali")
    m_end = smali_txt.find(".end method", m_start)
    if m_end == -1:
        raise RuntimeError("Unterminated scanApexPackages method in InstallPackageHelper.smali")

    method_body = smali_txt[m_start:m_end]
    if ":cond_gw_check_sdk" in method_body:
        return smali_txt
    if OLD_THROW_SNIPPET not in method_body:
        raise RuntimeError("Expected :cond_d7 PackageManagerException block not found in scanApexPackages")
    if method_body.count(OLD_THROW_SNIPPET) != 1:
        raise RuntimeError("Ambiguous :cond_d7 block count in scanApexPackages")

    patched_body = method_body.replace(OLD_THROW_SNIPPET, NEW_THROW_SNIPPET, 1)
    return smali_txt[:m_start] + patched_body + smali_txt[m_end:]


def _find_tool(name: str, extra_globs: list[str]) -> str:
    found = shutil.which(name)
    if found:
        return found
    for pattern in extra_globs:
        matches = sorted(Path("/").glob(pattern.lstrip("/")), reverse=True)
        for m in matches:
            if m.is_file() and os.access(m, os.X_OK):
                return str(m)
    raise RuntimeError(f"Required tool '{name}' not found on PATH or SDK")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--in-jar", type=Path, required=True)
    ap.add_argument("--out-jar", type=Path, required=True)
    ap.add_argument("--baksmali-jar", type=Path, required=True)
    ap.add_argument("--smali-jar", type=Path, required=True)
    args = ap.parse_args()

    zipalign = _find_tool("zipalign", ["/opt/android-sdk/build-tools/*/zipalign"])
    dexdump = shutil.which("dexdump")
    if not dexdump:
        matches = sorted(Path("/opt/android-sdk/build-tools").glob("*/dexdump"), reverse=True)
        if matches:
            dexdump = str(matches[0])

    with tempfile.TemporaryDirectory(prefix="patch_services_jar_") as td:
        td_path = Path(td)
        dex2_orig = td_path / "classes2.orig.dex"
        smali_dir = td_path / "smali_classes2"
        dex2_new = td_path / "classes2.new.dex"

        with zipfile.ZipFile(args.in_jar, "r") as zin:
            if "classes2.dex" not in zin.namelist():
                raise RuntimeError(f"classes2.dex not found in {args.in_jar}")
            dex2_orig.write_bytes(zin.read("classes2.dex"))

        subprocess.run(
            ["java", "-jar", str(args.baksmali_jar), "d", "-o", str(smali_dir), str(dex2_orig)],
            check=True,
        )

        target_smali = smali_dir / TARGET_CLASS
        if not target_smali.is_file():
            raise RuntimeError(f"{TARGET_CLASS} not found in classes2.dex")
        orig_txt = target_smali.read_text(encoding="utf-8")
        patched_txt = patch_install_package_helper(orig_txt)
        target_smali.write_text(patched_txt, encoding="utf-8")

        subprocess.run(
            ["java", "-jar", str(args.smali_jar), "a", "--api", "35", "-o", str(dex2_new), str(smali_dir)],
            check=True,
        )

        if dexdump:
            subprocess.run([dexdump, "-c", str(dex2_new)], check=True, stdout=subprocess.DEVNULL)

        unaligned = td_path / "services.unaligned.jar"
        new_dex2_bytes = dex2_new.read_bytes()
        with zipfile.ZipFile(args.in_jar, "r") as zin, zipfile.ZipFile(unaligned, "w") as zout:
            for info in zin.infolist():
                data = new_dex2_bytes if info.filename == "classes2.dex" else zin.read(info.filename)
                out_info = zipfile.ZipInfo(info.filename, date_time=(2009, 1, 1, 0, 0, 0))
                out_info.external_attr = info.external_attr
                compress = zipfile.ZIP_STORED if info.filename.endswith(".dex") else info.compress_type
                zout.writestr(out_info, data, compress_type=compress)

        args.out_jar.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([zipalign, "-f", "4", str(unaligned), str(args.out_jar)], check=True)
        subprocess.run([zipalign, "-c", "4", str(args.out_jar)], check=True)

        print(
            f"[patch_services_jar] Patched {TARGET_CLASS} (scanApexPackages vendor/odm SDK-36 skip) -> "
            f"{args.out_jar} ({args.out_jar.stat().st_size:,} B, zipalign -c 4 PASS)"
        )


if __name__ == "__main__":
    main()
