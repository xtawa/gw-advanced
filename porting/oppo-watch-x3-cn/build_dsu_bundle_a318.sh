#!/usr/bin/env bash
# Reproducible China OPPO Watch X3 (OWW261_11_A.318, project 25901, ColorOS 17.0.0 Watch 8.0)
# -> SM-L705F Stage-2 EROFS DSU Bundle Builder (v0.5.0)
#
# Reuses all shared Android 11 ARM32 HAL bridges, shims, SELinux bridge generator, and
# companion Watch* apps from ../oppo-watch-x2-cn/ while applying X3-specific identity props
# (OWW261 / 25901 / XL901 / SKU 00202511 / Simple.ogg), 320dpi density, dynamic BT model
# name ("OPPO Watch X3"), DH-only 140-method NFC JNI bridge, zero-IPC QPerformance stub,
# and X3 /system/reserve/* JNI .so pre-extraction.
#
# Usage:
#   ./build_dsu_bundle_a318.sh \
#     (--oww-parts /path/to/oww261_a318/parts | --oww-zip /path/to/OWW261_11_OTA_3180_all_*.zip) \
#     --vendor-selinux  /path/to/l705f/vendor/etc/selinux \
#     --odm-selinux     /path/to/l705f/odm/etc/selinux \
#     --out-dir         /path/to/dsu_out_oww261_a318_v0.5.0 \
#     [--vendor-root    /path/to/l705f/vendor/root] \
#     [--aosp-src       /home/antigravity/twrp_build/src] \
#     [--work-dir       /path/to/build_oww261_v0.5.0] \
#     [--erofs-bin-dir  /path/to/erofs-utils-1.8.9/bin] \
#     [--aosp-bt-lib    /path/to/libbluetooth_aosp11.so] \
#     [--bakasu-apk     /path/to/BakaSU-Wear.apk] \
#     [--mt-manager-apk /path/to/MTManager.apk] \
#     [--run-full-qemu]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
X2_SHARED_DIR="$(cd "${SCRIPT_DIR}/../oppo-watch-x2-cn" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

OWW_PARTS=""
OWW_ZIP=""
VENDOR_SELINUX=""
ODM_SELINUX=""
VENDOR_ROOT=""
OUT_DIR=""
AOSP_SRC="/home/antigravity/twrp_build/src"
WORK_DIR=""
EROFS_BIN_DIR=""
AOSP_BT_LIB="${AOSP_LIBBLUETOOTH:-}"
AOSP_NFC_JNI="${AOSP_LIBNFC_JNI:-}"
AOSP_NFC_APK="${AOSP_NFC_NCI_APK:-}"
RUN_FULL_QEMU=0
BAKASU_APK="${BAKASU_WEAR_APK:-}"
BAKASU_APK_URL="https://github.com/Baka-SU/BakaSU/releases/download/v1.0.0/BakaSU_v1.0.0_35341-wear-armeabi-v7a-release.apk"
BAKASU_APK_SHA256="898cb340d3ed54637f7c49a79bca2e1d902a46229fd4cc6e2b874576674c6ff7"
BAKASU_KSUD_SHA256="0e1916d83d6aca3f464888ac035e765fdbe3d07eb26469d6b1b96f5fcba98a77"
MT_APK="${MT_MANAGER_APK:-}"
MT_APK_URL="https://pan.mt2.cn/apk/26122081"
MT_APK_SHA256="44eb58584727b27161c502b9ced19166121877225ef3e8718904271ffa271058"
WATCH_BACK_APK="${WATCH_BACK_KEY_APK:-}"
NFC_CARD_APK="${NFC_CARD_APK:-}"
WATCH_BEZEL_APK="${WATCH_BEZEL_TUNE_APK:-}"
WATCH_LOGREC_APK="${WATCH_LOG_RECORDER_APK:-}"
WATCH_ENGMENU_APK="${WATCH_ENG_MENU_APK:-}"
WATCH_PHOTOPICKER_APK="${WATCH_PHOTO_PICKER_APK:-}"
WATCH_KEYREMAP_APK="${WATCH_KEY_REMAP_APK:-}"
WATCH_MINIMAL_APK="${WATCH_MINIMAL_MODE_APK:-}"

while [ $# -gt 0 ]; do
    case "$1" in
        --oww-parts)             OWW_PARTS="$2"; shift 2 ;;
        --oww-zip)               OWW_ZIP="$2"; shift 2 ;;
        --vendor-selinux)        VENDOR_SELINUX="$2"; shift 2 ;;
        --odm-selinux)           ODM_SELINUX="$2"; shift 2 ;;
        --vendor-root)           VENDOR_ROOT="$2"; shift 2 ;;
        --out-dir)               OUT_DIR="$2"; shift 2 ;;
        --aosp-src)              AOSP_SRC="$2"; shift 2 ;;
        --work-dir)              WORK_DIR="$2"; shift 2 ;;
        --erofs-bin-dir)         EROFS_BIN_DIR="$2"; shift 2 ;;
        --aosp-bt-lib)           AOSP_BT_LIB="$2"; shift 2 ;;
        --aosp-nfc-jni)          AOSP_NFC_JNI="$2"; shift 2 ;;
        --aosp-nfc-apk)          AOSP_NFC_APK="$2"; shift 2 ;;
        --bakasu-apk)            BAKASU_APK="$2"; shift 2 ;;
        --mt-manager-apk)        MT_APK="$2"; shift 2 ;;
        --nfc-card-apk)          NFC_CARD_APK="$2"; shift 2 ;;
        --watch-back-apk)        WATCH_BACK_APK="$2"; shift 2 ;;
        --watch-bezel-apk)       WATCH_BEZEL_APK="$2"; shift 2 ;;
        --watch-logrec-apk)      WATCH_LOGREC_APK="$2"; shift 2 ;;
        --watch-engmenu-apk)     WATCH_ENGMENU_APK="$2"; shift 2 ;;
        --watch-photopicker-apk) WATCH_PHOTOPICKER_APK="$2"; shift 2 ;;
        --watch-keyremap-apk)    WATCH_KEYREMAP_APK="$2"; shift 2 ;;
        --watch-minimal-apk)     WATCH_MINIMAL_APK="$2"; shift 2 ;;
        --run-full-qemu)         RUN_FULL_QEMU=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if { [ -z "$OWW_PARTS" ] && [ -z "$OWW_ZIP" ]; } || [ -z "$VENDOR_SELINUX" ] || [ -z "$ODM_SELINUX" ] || [ -z "$OUT_DIR" ]; then
    echo "Usage: $0 (--oww-parts <dir> | --oww-zip <OWW261_OTA.zip>) --vendor-selinux <dir> --odm-selinux <dir> --out-dir <dir> [options]" >&2
    exit 2
fi

if [ -z "$VENDOR_ROOT" ]; then
    CANDIDATE_VROOT="$(cd "${VENDOR_SELINUX}/../.." 2>/dev/null && pwd || true)"
    if [ -d "${CANDIDATE_VROOT}/lib" ]; then
        VENDOR_ROOT="$CANDIDATE_VROOT"
    fi
fi

if [ -n "$EROFS_BIN_DIR" ]; then
    export PATH="${EROFS_BIN_DIR}:${PATH}"
fi
MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo '[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
echo "[INFO] Using $(command -v mkfs.erofs) (version ${MKFS_VER:-unknown})"
if echo "${MKFS_VER:-}" | grep -qE '^1\.[0-7](\.|$)'; then
    echo "[ERROR] mkfs.erofs ${MKFS_VER} has a known --tar=f large-image corruption bug! Pass --erofs-bin-dir pointing to erofs-utils >= 1.8.9." >&2
    exit 1
fi

[ -n "$WORK_DIR" ] || WORK_DIR="${OUT_DIR}/../build_oww261_v0.5.0"
BRIDGES_DIR="${WORK_DIR}/bridges"
SELINUX_SRC="${WORK_DIR}/selinux_src"
SELINUX_OUT="${WORK_DIR}/selinux"

mkdir -p "$OUT_DIR" "$BRIDGES_DIR" "$SELINUX_SRC" "$SELINUX_OUT"

# Optional auto-unpack of official OWW261_11_OTA_3180_all_*.zip (brotli + sdat2img)
if [ -z "$OWW_PARTS" ] && [ -n "$OWW_ZIP" ]; then
    if [ ! -f "$OWW_ZIP" ]; then
        echo "[ERROR] OWW261 OTA zip not found: $OWW_ZIP" >&2
        exit 1
    fi
    OWW_PARTS="${WORK_DIR}/oww261_parts"
    if [ ! -s "${OWW_PARTS}/system.img" ] || [ ! -s "${OWW_PARTS}/system_ext.img" ] || [ ! -s "${OWW_PARTS}/product.img" ]; then
        echo "========================================================================"
        echo "STEP 0/6: Extracting OWW261 A.318 ext4 images from $(basename "$OWW_ZIP")"
        echo "========================================================================"
        mkdir -p "$OWW_PARTS"
        python3 - "$OWW_ZIP" "$OWW_PARTS" <<'PY'
import os, subprocess, sys, zipfile

zip_path, out_dir = sys.argv[1:3]
BLOCK_SIZE = 4096

def parse_ranges(s: str):
    nums = [int(x) for x in s.split(",")]
    assert nums[0] == len(nums) - 1 and nums[0] % 2 == 0
    return [(nums[i], nums[i + 1]) for i in range(1, len(nums), 2)]

def sdat2img(tl_path: str, dat_path: str, img_path: str) -> None:
    lines = [l.strip() for l in open(tl_path, "r", encoding="utf-8") if l.strip()]
    ver = int(lines[0])
    idx = 2 if ver < 2 else 4
    cmds, max_blk = [], 0
    for l in lines[idx:]:
        parts = l.split(" ")
        if parts[0] in ("erase", "new", "zero"):
            rset = parse_ranges(parts[1])
            cmds.append((parts[0], rset))
            for _, b in rset:
                if b > max_blk:
                    max_blk = b
    with open(dat_path, "rb") as dat_f, open(img_path, "wb") as out_f:
        out_f.truncate(max_blk * BLOCK_SIZE)
        for cmd, rset in cmds:
            if cmd == "new":
                for a, b in rset:
                    out_f.seek(a * BLOCK_SIZE)
                    rem = (b - a) * BLOCK_SIZE
                    while rem > 0:
                        chunk = dat_f.read(min(rem, 4 * 1024 * 1024))
                        if not chunk:
                            raise RuntimeError(f"Unexpected EOF in {dat_path}")
                        out_f.write(chunk)
                        rem -= len(chunk)

with zipfile.ZipFile(zip_path, "r") as zf:
    for part in ("system", "system_ext", "product"):
        img = os.path.join(out_dir, f"{part}.img")
        if os.path.isfile(img) and os.path.getsize(img) > 0:
            continue
        tl = os.path.join(out_dir, f"{part}.transfer.list")
        br = os.path.join(out_dir, f"{part}.new.dat.br")
        dat = os.path.join(out_dir, f"{part}.new.dat")
        print(f"[INFO] Extracting {part}.img from {os.path.basename(zip_path)}...", flush=True)
        open(tl, "wb").write(zf.read(f"{part}.transfer.list"))
        with zf.open(f"{part}.new.dat.br") as src, open(br, "wb") as dst:
            while True:
                buf = src.read(8 * 1024 * 1024)
                if not buf:
                    break
                dst.write(buf)
        subprocess.run(["brotli", "-d", "-f", br, "-o", dat], check=True)
        os.remove(br)
        sdat2img(tl, dat, img)
        os.remove(dat)
        os.remove(tl)
        print(f"[PASS] Extracted {img} ({os.path.getsize(img)} B)", flush=True)
PY
    fi
fi

SYS_SRC="${OWW_PARTS}/system.img"
SEXT_SRC="${OWW_PARTS}/system_ext.img"
PROD_SRC="${OWW_PARTS}/product.img"
for f in "$SYS_SRC" "$SEXT_SRC" "$PROD_SRC"; do
    if [ ! -f "$f" ]; then
        echo "[ERROR] Missing OWW261 A.318 ext4 source image: $f" >&2
        exit 1
    fi
done

echo "========================================================================"
echo "STEP 1/6: Building OWW261 A.318 ARM32 shims + 14 HAL bridges + staging APKs"
echo "========================================================================"
BRIDGE_EXTRA=(--enable-radio)
[ -n "$VENDOR_ROOT" ] && BRIDGE_EXTRA+=(--vendor-root "$VENDOR_ROOT")
[ -n "$AOSP_BT_LIB" ] && BRIDGE_EXTRA+=(--aosp-bt-lib "$AOSP_BT_LIB")
[ "$RUN_FULL_QEMU" -eq 0 ] && BRIDGE_EXTRA+=(--no-tests)
bash "${X2_SHARED_DIR}/build_bridges.sh" \
    --oww-system "$SYS_SRC" \
    --aosp-src   "$AOSP_SRC" \
    --out-dir    "$BRIDGES_DIR" \
    "${BRIDGE_EXTRA[@]}"

# Stage official BakaSU Wear ARM32 APK + libksud.so (no binaries committed to git)
BAKASU_STAGE_DIR="${BRIDGES_DIR}/bakasu"
mkdir -p "$BAKASU_STAGE_DIR"
if [ -z "$BAKASU_APK" ]; then
    for cand in \
        "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk" \
        "${WORK_DIR}/../bakasu_apks/bakasu_v1.0.0_wear_arm32.apk" \
        "${WORK_DIR}/../../bakasu_apks/bakasu_v1.0.0_wear_arm32.apk"; do
        if [ -f "$cand" ]; then
            BAKASU_APK="$cand"
            break
        fi
    done
fi
if [ -z "$BAKASU_APK" ] || [ ! -f "$BAKASU_APK" ]; then
    BAKASU_APK="${BAKASU_STAGE_DIR}/BakaSU-Wear.apk"
    echo "[INFO] Fetching official BakaSU Wear ARM32 APK from GitHub release..."
    curl -fsSL "$BAKASU_APK_URL" -o "${BAKASU_APK}.tmp"
    mv "${BAKASU_APK}.tmp" "$BAKASU_APK"
fi
GOT_APK_SHA="$(sha256sum "$BAKASU_APK" | awk '{print $1}')"
if [ "$GOT_APK_SHA" != "$BAKASU_APK_SHA256" ]; then
    echo "[ERROR] BakaSU APK SHA-256 mismatch: got ${GOT_APK_SHA}, expected ${BAKASU_APK_SHA256}" >&2
    exit 1
fi
if [ "$(readlink -f "$BAKASU_APK")" != "$(readlink -f "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk")" ]; then
    cp -f "$BAKASU_APK" "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk"
fi
python3 - "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk" "${BAKASU_STAGE_DIR}/ksud" "$BAKASU_KSUD_SHA256" <<'PY'
import hashlib, os, sys, zipfile
apk_path, out_ksud, want_sha = sys.argv[1:4]
with zipfile.ZipFile(apk_path, "r") as zf:
    data = zf.read("lib/armeabi-v7a/libksud.so")
got = hashlib.sha256(data).hexdigest()
if got != want_sha:
    raise SystemExit(f"[ERROR] Extracted libksud.so SHA-256 mismatch: {got} != {want_sha}")
with open(out_ksud, "wb") as fp:
    fp.write(data)
os.chmod(out_ksud, 0o755)
print(f"[PASS] Staged BakaSU-Wear.apk + ksud ({len(data)} B, sha256={got[:16]}...)")
PY

# Stage official MT Manager APK
TOOLS_STAGE_DIR="${BRIDGES_DIR}/tools"
mkdir -p "$TOOLS_STAGE_DIR"
if [ -z "$MT_APK" ]; then
    for cand in \
        "${TOOLS_STAGE_DIR}/MTManager.apk" \
        "${WORK_DIR}/../tools_apks/MTManager.apk" \
        "${WORK_DIR}/../../tools_apks/MTManager.apk"; do
        if [ -f "$cand" ]; then
            MT_APK="$cand"
            break
        fi
    done
fi
if [ -z "$MT_APK" ] || [ ! -f "$MT_APK" ]; then
    MT_APK="${TOOLS_STAGE_DIR}/MTManager.apk"
    echo "[INFO] Fetching official MT Manager APK..."
    curl -fsSL -A "Mozilla/5.0" "$MT_APK_URL" -o "${MT_APK}.tmp"
    mv "${MT_APK}.tmp" "$MT_APK"
fi
GOT_MT_SHA="$(sha256sum "$MT_APK" | awk '{print $1}')"
if [ "$GOT_MT_SHA" != "$MT_APK_SHA256" ]; then
    echo "[ERROR] MTManager.apk SHA-256 mismatch: got ${GOT_MT_SHA}, expected ${MT_APK_SHA256}" >&2
    exit 1
fi
if [ "$(readlink -f "$MT_APK")" != "$(readlink -f "${TOOLS_STAGE_DIR}/MTManager.apk")" ]; then
    cp -f "$MT_APK" "${TOOLS_STAGE_DIR}/MTManager.apk"
fi
echo "[PASS] Staged MTManager.apk (sha256=${GOT_MT_SHA:0:16}...)"

# Retain signatures across incremental upgrades. A new signing key prevents
# PackageManager from replacing the old tool APKs with data intact.
if [ -z "${WATCH_TOOLS_KEYSTORE:-}" ]; then
    WATCH_TOOLS_KEYSTORE="${WORK_DIR}/watchback.jks"
    if [ ! -f "$WATCH_TOOLS_KEYSTORE" ] && [ -f "${WORK_DIR}/../build_oww261_v0.4.8/watchback.jks" ]; then
        WATCH_TOOLS_KEYSTORE="${WORK_DIR}/../build_oww261_v0.4.8/watchback.jks"
    fi
    if [ ! -f "$WATCH_TOOLS_KEYSTORE" ] && [ -f "${WORK_DIR}/../build_oww261_v0.4.7/watchback.jks" ]; then
        WATCH_TOOLS_KEYSTORE="${WORK_DIR}/../build_oww261_v0.4.7/watchback.jks"
    fi
elif [ ! -f "$WATCH_TOOLS_KEYSTORE" ]; then
    echo "[ERROR] WATCH_TOOLS_KEYSTORE does not exist" >&2
    exit 1
fi

# Stage pure-source Watch companion APKs (WatchBackKey, WatchBezelTune, WatchLogRecorder, WatchEngMenu)
stage_source_apk() {
    local var_val="$1"
    local apk_name="$2"
    local app_subdir="$3"
    local chosen="$var_val"
    # Old prebuilt copies lack the scene observer or still contain Siren.
    if [ -z "$chosen" ] && [ "$app_subdir" != watch_back_key ] && [ "$app_subdir" != watch_key_siren ]; then
        for cand in \
            "${WORK_DIR}/../tools_apks/${apk_name}" \
            "${WORK_DIR}/../../tools_apks/${apk_name}" \
            "${TOOLS_STAGE_DIR}/${apk_name}"; do
            if [ -f "$cand" ]; then
                chosen="$cand"
                break
            fi
        done
    fi
    if [ -z "$chosen" ] || [ ! -f "$chosen" ]; then
        chosen="${TOOLS_STAGE_DIR}/${apk_name}"
        echo "[INFO] Building ${apk_name} from pure source..."
        bash "${X2_SHARED_DIR}/apps/${app_subdir}/build_apk.sh" \
            --out "$chosen" \
            --keystore "$WATCH_TOOLS_KEYSTORE"
    elif [ "$(readlink -f "$chosen")" != "$(readlink -f "${TOOLS_STAGE_DIR}/${apk_name}")" ]; then
        cp -f "$chosen" "${TOOLS_STAGE_DIR}/${apk_name}"
    fi
    local sha
    sha="$(sha256sum "${TOOLS_STAGE_DIR}/${apk_name}" | awk '{print $1}')"
    echo "[PASS] Staged ${apk_name} (sha256=${sha:0:16}...)"
}

stage_source_apk "$WATCH_BACK_APK"        "WatchBackKey.apk"     "watch_back_key"
stage_source_apk "$WATCH_BEZEL_APK"       "WatchBezelTune.apk"   "watch_bezel_tune"
stage_source_apk "$WATCH_LOGREC_APK"      "WatchLogRecorder.apk" "watch_log_recorder"
stage_source_apk "$WATCH_ENGMENU_APK"     "WatchEngMenu.apk"     "watch_eng_menu"
stage_source_apk "$WATCH_PHOTOPICKER_APK" "WatchPhotoPicker.apk" "watch_photo_picker"
stage_source_apk "$WATCH_KEYREMAP_APK"    "WatchKeyRemap.apk"    "watch_key_siren"
stage_source_apk "$WATCH_MINIMAL_APK"     "WatchMinimalMode.apk" "watch_minimal_mode"

python3 "$SCRIPT_DIR/stage_nfc_card.py" "${TOOLS_STAGE_DIR}/NfcCardEmulator.apk" \
    --source "$NFC_CARD_APK"
if [ "${X3_KEEP_STOCK_WEBVIEW:-0}" != 1 ]; then
    python3 "$SCRIPT_DIR/stage_webview.py" "${TOOLS_STAGE_DIR}/webview.apk"
fi

# Auto-discover optional clean AOSP 11 ARM32 libnfc_nci_jni.so override
if [ -z "$AOSP_NFC_JNI" ] && [ -n "$AOSP_BT_LIB" ]; then
    BT_DIR="$(dirname "$AOSP_BT_LIB")"
    for cand in "${BT_DIR}/libnfc_nci_jni.so" "${BT_DIR}/libnfc_nci_jni_aosp11.so"; do
        if [ -f "$cand" ]; then
            AOSP_NFC_JNI="$cand"
            break
        fi
    done
fi
if [ -z "$AOSP_NFC_APK" ] && [ -n "$AOSP_NFC_JNI" ]; then
    NFC_DIR="$(dirname "$AOSP_NFC_JNI")"
    for cand in "${NFC_DIR}/NfcNci.apk" "${NFC_DIR}/NfcNci_aosp11.apk"; do
        if [ -f "$cand" ]; then
            AOSP_NFC_APK="$cand"
            break
        fi
    done
fi

# Pre-extract ALL ARM32 JNI .so libs from EVERY X3 /system/reserve/*/*.apk (19 JNI apps incl.
# HeyEcg, HeyHealthAssessment, HeyResearch, HeyStress, HeySports, HeyWallet, LiCarWatch, etc.)
RESERVE_LIBS_DIR="${BRIDGES_DIR}/reserve_libs"
rm -rf "$RESERVE_LIBS_DIR"
mkdir -p "$RESERVE_LIBS_DIR"
python3 - "$SYS_SRC" "$RESERVE_LIBS_DIR" <<'PY'
import os, subprocess, sys, tempfile, zipfile

sys_img, out_root = sys.argv[1:3]
ls_out = subprocess.check_output(
    ["debugfs", "-R", "ls -p system/reserve", sys_img],
    text=True, stderr=subprocess.DEVNULL
)
reserve_apps = []
for line in ls_out.splitlines():
    parts = line.split("/")
    if len(parts) >= 6 and parts[5] and parts[5] not in (".", ".."):
        reserve_apps.append(parts[5])

with tempfile.TemporaryDirectory() as td:
    total = 0
    apps_with_libs = []
    manifest = []
    for app in sorted(reserve_apps):
        apk_tmp = os.path.join(td, f"{app}.apk")
        rc = subprocess.run(
            ["debugfs", "-R", f"dump system/reserve/{app}/{app}.apk {apk_tmp}", sys_img],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        ).returncode
        if rc != 0 or not os.path.isfile(apk_tmp) or os.path.getsize(apk_tmp) == 0:
            continue
        try:
            zf = zipfile.ZipFile(apk_tmp, "r")
        except zipfile.BadZipFile:
            continue
        with zf:
            sos = sorted(
                n for n in zf.namelist()
                if n.startswith("lib/armeabi-v7a/") and n.endswith(".so") and "/" not in n[len("lib/armeabi-v7a/"):]
            )
            if not sos:
                continue
            out_dir = os.path.join(out_root, app, "lib", "arm")
            os.makedirs(out_dir, exist_ok=True)
            for member in sos:
                so = os.path.basename(member)
                dst = os.path.join(out_dir, so)
                with open(dst, "wb") as fp:
                    fp.write(zf.read(member))
                os.chmod(dst, 0o755)
                manifest.append((app, so))
                total += 1
            apps_with_libs.append(app)
    with open(os.path.join(out_root, "manifest.txt"), "w", encoding="utf-8") as fp:
        for app, so in manifest:
            fp.write(f"{app}\t{so}\n")
    print(f"[PASS] Extracted {total} X3 reserve ARM32 JNI .so libs across {len(apps_with_libs)} apps: {apps_with_libs}")
PY

echo "========================================================================"
echo "STEP 2/6: Focused checks (xmllint + composer/sensors/dcc/bezel/light QEMU --self-test)"
echo "========================================================================"
if command -v xmllint >/dev/null 2>&1; then
    xmllint --noout "${X2_SHARED_DIR}/overlay_files/oww251_bridges.xml"
    xmllint --noout "${SCRIPT_DIR}/overlay_files/oww261_radio_bridge.xml"
    xmllint --noout "${X2_SHARED_DIR}/overlay_files/audio_policy_configuration_a2dp_offload_disabled.xml"
    echo "[PASS] xmllint verified oww251_bridges.xml, oww261_radio_bridge.xml & audio_policy_configuration_a2dp_offload_disabled.xml"
fi

if [ "$RUN_FULL_QEMU" -eq 0 ] && command -v qemu-arm-static >/dev/null 2>&1; then
    CLANG_BIN="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/bin"
    CLANGPP="$CLANG_BIN/clang++"
    RT_BUILTINS="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/lib64/clang/12.0.7/lib/linux/libclang_rt.builtins-arm-android.a"
    CLANG_INC="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/lib64/clang/12.0.7/include"
    CRT_SO_BEG="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtbegin_so/android_arm_armv7-a-neon/crtbegin_so.o"
    CRT_SO_END="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtend_so/android_arm_armv7-a-neon/obj/bionic/libc/arch-common/bionic/crtend_so.o"
    QROOT="${BRIDGES_DIR}/work/qemu_test_root"
    SYSROOT="${BRIDGES_DIR}/work/sysroot"
    OBJ="${BRIDGES_DIR}/work/obj"
    rm -rf "$QROOT"
    mkdir -p "$QROOT/system/bin" "$QROOT/system/lib" "$QROOT/tmp"
    cp "$SYSROOT/bin/linker" "$QROOT/system/bin/linker"
    cp "$SYSROOT/lib/"*.so "$QROOT/system/lib/"
    cp "$BRIDGES_DIR/lib/"*.so "$QROOT/system/lib/"

    cat > "${BRIDGES_DIR}/work/qemu_mock_procstate.cpp" <<'EOF'
namespace android {
class ProcessState {
public:
    struct SpNull {
        void* m_ptr;
        SpNull() : m_ptr(nullptr) {}
        ~SpNull() {}
    };
    static SpNull self();
};
ProcessState::SpNull ProcessState::self() { return SpNull(); }
}
EOF
    "$CLANGPP" --target=armv7a-linux-androideabi30 -march=armv7-a -mfpu=neon -mfloat-abi=softfp \
        -std=c++17 -fPIC -O2 -fno-exceptions -fno-rtti -nostdinc++ -nostdinc \
        -isystem "$AOSP_SRC/external/libcxx/include" \
        -isystem "$AOSP_SRC/bionic/libc/include" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/uapi" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/uapi/asm-arm" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/android/uapi" \
        -isystem "$CLANG_INC" \
        -c "${BRIDGES_DIR}/work/qemu_mock_procstate.cpp" -o "$OBJ/qemu_mock_procstate.o"
    "$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
        -Wl,-soname,libqemu_mock_procstate.so -Wl,--hash-style=gnu -Wl,--no-undefined \
        "$CRT_SO_BEG" "$OBJ/qemu_mock_procstate.o" \
        -L"$SYSROOT/lib" -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
        -o "$QROOT/system/lib/libqemu_mock_procstate.so"

    cat > "${BRIDGES_DIR}/work/qemu_mock_dcc_ps.cpp" <<'EOF'
#include <stdint.h>
#include <string.h>
#include <utils/RefBase.h>
namespace android {
class FakeProcessState : public virtual RefBase {
public:
    uint8_t pad[1024];
    FakeProcessState() { memset(pad, 0, sizeof(pad)); }
};
class ProcessState {
public:
    struct SpDummy {
        void* m_ptr;
        explicit SpDummy(void* p) : m_ptr(p) {}
        ~SpDummy() {}
    };
    static SpDummy self();
    static SpDummy selfOrNull();
};
static FakeProcessState* getFake() {
    static FakeProcessState* s = nullptr;
    if (!s) s = new FakeProcessState();
    s->incStrong(nullptr);
    return s;
}
ProcessState::SpDummy ProcessState::self() { return SpDummy(getFake()); }
ProcessState::SpDummy ProcessState::selfOrNull() { return SpDummy(getFake()); }
}
EOF
    "$CLANGPP" --target=armv7a-linux-androideabi30 -march=armv7-a -mfpu=neon -mfloat-abi=softfp \
        -std=c++17 -fPIC -O2 -fno-exceptions -fno-rtti -nostdinc++ -nostdinc \
        -isystem "$AOSP_SRC/external/libcxx/include" \
        -isystem "$AOSP_SRC/bionic/libc/include" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/uapi" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/uapi/asm-arm" \
        -isystem "$AOSP_SRC/bionic/libc/kernel/android/uapi" \
        -isystem "$CLANG_INC" \
        -I"$AOSP_SRC/system/core/libutils/include" \
        -I"$AOSP_SRC/system/core/include" \
        -c "${BRIDGES_DIR}/work/qemu_mock_dcc_ps.cpp" -o "$OBJ/qemu_mock_dcc_ps.o"
    "$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
        -Wl,-soname,libqemu_mock_dcc_ps.so -Wl,--hash-style=gnu -Wl,--no-undefined \
        "$CRT_SO_BEG" "$OBJ/qemu_mock_dcc_ps.o" \
        -L"$SYSROOT/lib" -lutils -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
        -o "$QROOT/system/lib/libqemu_mock_dcc_ps.so"
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.graphics.composer@2.1-service.bridge" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib LD_PRELOAD=/system/lib/libqemu_mock_procstate.so \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.sensors@2.1-service.bridge" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib LD_PRELOAD=/system/lib/libqemu_mock_dcc_ps.so \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/dccservice_stub" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/gw_bezel_daemon" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.light@2.0-service.bridge" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.health@2.1-service.bridge" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.thermal@2.0-service.bridge" --self-test
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$BRIDGES_DIR/bin/android.hardware.radio@1.4-service.bridge" --self-test
    echo "[PASS] Focused ARM32 QEMU composer + sensors + dccservice_stub + gw_bezel_daemon + light/lmvibrator + health/wpc-adt + thermal + radio@1.4 --self-test OK"
fi

echo "========================================================================"
echo "STEP 3/6: Generating & verifying OWW261 A.318 Android 11 -> 202504 SELinux bridge"
echo "========================================================================"
debugfs -R "dump /system/etc/selinux/plat_sepolicy.cil ${SELINUX_SRC}/plat_sepolicy.cil" "$SYS_SRC" >/dev/null
debugfs -R "dump /system/etc/selinux/plat_file_contexts ${SELINUX_SRC}/plat_file_contexts" "$SYS_SRC" >/dev/null
debugfs -R "dump /system/etc/selinux/plat_service_contexts ${SELINUX_SRC}/plat_service_contexts" "$SYS_SRC" >/dev/null
debugfs -R "dump /etc/selinux/system_ext_sepolicy.cil ${SELINUX_SRC}/system_ext_sepolicy.cil" "$SEXT_SRC" >/dev/null
debugfs -R "dump /etc/selinux/system_ext_file_contexts ${SELINUX_SRC}/system_ext_file_contexts" "$SEXT_SRC" >/dev/null
debugfs -R "dump /etc/selinux/product_sepolicy.cil ${SELINUX_SRC}/product_sepolicy.cil" "$PROD_SRC" >/dev/null
debugfs -R "dump /etc/selinux/product_file_contexts ${SELINUX_SRC}/product_file_contexts" "$PROD_SRC" >/dev/null

SECILC_ARGS=()
[ -x "${AOSP_SRC}/out/host/linux-x86/bin/secilc" ] && SECILC_ARGS+=(--secilc "${AOSP_SRC}/out/host/linux-x86/bin/secilc")
[ -x "${AOSP_SRC}/out/host/linux-x86/bin/checkfc" ] && SECILC_ARGS+=(--checkfc "${AOSP_SRC}/out/host/linux-x86/bin/checkfc")

python3 "${X2_SHARED_DIR}/selinux/generate_202504_bridge.py" \
    --enable-radio \
    --oww-plat       "${SELINUX_SRC}/plat_sepolicy.cil" \
    --oww-sext       "${SELINUX_SRC}/system_ext_sepolicy.cil" \
    --oww-prod       "${SELINUX_SRC}/product_sepolicy.cil" \
    --vendor-selinux "$VENDOR_SELINUX" \
    --odm-selinux    "$ODM_SELINUX" \
    --out-dir        "$SELINUX_OUT" \
    --oww-plat-fc    "${SELINUX_SRC}/plat_file_contexts" \
    --oww-plat-sc    "${SELINUX_SRC}/plat_service_contexts" \
    --oww-sext-fc    "${SELINUX_SRC}/system_ext_file_contexts" \
    --oww-prod-fc    "${SELINUX_SRC}/product_file_contexts" \
    "${SECILC_ARGS[@]}"

if command -v qemu-arm-static >/dev/null 2>&1 && [ -f "${SELINUX_OUT}/sepolicy_verified.bin" ]; then
    QROOT="${BRIDGES_DIR}/work/qemu_test_root"
    if [ -d "$QROOT/system/bin" ]; then
        debugfs -R "dump /system/bin/secilc ${QROOT}/system/bin/secilc" "$SYS_SRC" >/dev/null 2>&1 || true
        chmod +x "${QROOT}/system/bin/secilc" 2>/dev/null || true
        mkdir -p "${QROOT}/system/bin/bootstrap"
        ln -sf ../linker "${QROOT}/system/bin/bootstrap/linker"
        if [ -x "${QROOT}/system/bin/secilc" ]; then
            mkdir -p "${QROOT}/tmp/cil"
            cp "${SELINUX_OUT}/plat_sepolicy.cil" "${SELINUX_OUT}/202504.cil" \
               "${SELINUX_SRC}/system_ext_sepolicy.cil" "${SELINUX_SRC}/product_sepolicy.cil" \
               "${VENDOR_SELINUX}/plat_pub_versioned.cil" "${VENDOR_SELINUX}/vendor_sepolicy.cil" \
               "${QROOT}/tmp/cil/"
            ODM_ARG=()
            if [ -f "${ODM_SELINUX}/odm_sepolicy.cil" ]; then
                cp "${ODM_SELINUX}/odm_sepolicy.cil" "${QROOT}/tmp/cil/"
                ODM_ARG=("/tmp/cil/odm_sepolicy.cil")
            fi
            unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
                qemu-arm-static -L "$QROOT" "${QROOT}/system/bin/secilc" \
                -m -M true -G -N -c 30 \
                /tmp/cil/plat_sepolicy.cil /tmp/cil/202504.cil \
                /tmp/cil/system_ext_sepolicy.cil /tmp/cil/product_sepolicy.cil \
                /tmp/cil/plat_pub_versioned.cil /tmp/cil/vendor_sepolicy.cil \
                "${ODM_ARG[@]}" \
                -o "${QROOT}/tmp/cil/sepolicy_arm32.bin" -f /dev/null
            H_SHA="$(sha256sum "${SELINUX_OUT}/sepolicy_verified.bin" | awk '{print $1}')"
            A_SHA="$(sha256sum "${QROOT}/tmp/cil/sepolicy_arm32.bin" | awk '{print $1}')"
            if [ "$H_SHA" != "$A_SHA" ]; then
                echo "[ERROR] Host secilc ($H_SHA) != ARM32 A.318 secilc ($A_SHA)!" >&2
                exit 1
            fi
            echo "[PASS] Host & ARM32 OWW261 A.318 secilc bit-identical: ${H_SHA}"
        fi
    fi
fi

HOST_INIT_VERIFIER="${AOSP_SRC}/out/host/linux-x86/bin/host_init_verifier"
if [ -x "$HOST_INIT_VERIFIER" ]; then
    HIV_DIR="${WORK_DIR}/hiv_check"
    rm -rf "$HIV_DIR"
    mkdir -p "$HIV_DIR/system/etc/init"
    cp "${SCRIPT_DIR}/overlay_files/gw_oww261_port_a318.rc" "$HIV_DIR/system/etc/init/gw_oww251_port.rc"
    cp "${X2_SHARED_DIR}/overlay_files/gw_oww251_diag.rc" \
       "${X2_SHARED_DIR}/overlay_files/hwservicemanager.rc" \
       "${X2_SHARED_DIR}/overlay_files/servicemanager.rc" \
       "${X2_SHARED_DIR}/overlay_files/bpfloader.rc" \
       "${X2_SHARED_DIR}/overlay_files/logd.rc" \
       "$HIV_DIR/system/etc/init/"
    debugfs -R "dump /system/etc/passwd ${HIV_DIR}/passwd" "$SYS_SRC" >/dev/null 2>&1 || true
    debugfs -R "dump /system/etc/group ${HIV_DIR}/group" "$SYS_SRC" >/dev/null 2>&1 || true
    debugfs -R "dump /system/etc/selinux/plat_property_contexts ${HIV_DIR}/plat_property_contexts" "$SYS_SRC" >/dev/null 2>&1 || true
    HIV_ARGS=(--property-contexts="${HIV_DIR}/plat_property_contexts")
    [ -s "${HIV_DIR}/passwd" ] && HIV_ARGS+=(-p "${HIV_DIR}/passwd")
    [ -s "${HIV_DIR}/group" ] && HIV_ARGS+=(-g "${HIV_DIR}/group")
    for rc in gw_oww251_port.rc gw_oww251_diag.rc hwservicemanager.rc servicemanager.rc bpfloader.rc logd.rc; do
        "$HOST_INIT_VERIFIER" "${HIV_ARGS[@]}" "$HIV_DIR/system/etc/init/$rc"
    done
    echo "[PASS] host_init_verifier verified all 6 X3 init .rc scripts with 0 errors"
fi

echo "========================================================================"
echo "STEP 4/6: Resolving declarative preadapt_config_a318.json"
echo "========================================================================"
RESOLVED_CFG="${WORK_DIR}/preadapt_config_a318.resolved.json"
python3 - "$SCRIPT_DIR/preadapt_config_a318.json" "$RESOLVED_CFG" "$SCRIPT_DIR" "$X2_SHARED_DIR" "$BRIDGES_DIR" "$SELINUX_OUT" "${AOSP_NFC_JNI:-}" "${AOSP_NFC_APK:-}" <<'PY'
import json, os, sys
src_cfg, dst_cfg, script_dir, x2_dir, bridges_dir, selinux_dir, aosp_nfc_jni, aosp_nfc_apk = sys.argv[1:9]
cfg = json.load(open(src_cfg, "r", encoding="utf-8"))
if os.environ.get("X3_KEEP_STOCK_WEBVIEW") == "1":
    product = cfg["partitions"]["product"]
    product["add_files"] = [f for f in product["add_files"] if f["path"] != "app/webview/webview.apk"]
    product["delete_paths"] = [p for p in product["delete_paths"] if not p.startswith("app/webview/")]
for part in cfg["partitions"].values():
    for f in part.get("add_files", []):
        s = f["source"]
        s = s.replace("@X2_SHARED_DIR@", os.path.abspath(x2_dir))
        s = s.replace("@BUILD_BRIDGES_DIR@", os.path.abspath(bridges_dir))
        s = s.replace("@BUILD_SELINUX_DIR@", os.path.abspath(selinux_dir))
        if not os.path.isabs(s):
            s = os.path.abspath(os.path.join(script_dir, s))
        if not os.path.isfile(s):
            raise SystemExit(f"[ERROR] Resolved overlay file not found: {s}")
        f["source"] = s

sys_part = cfg["partitions"]["system"]
existing_dirs = {d["path"] for d in sys_part.get("add_dirs", [])}
existing_files = {f["path"] for f in sys_part.get("add_files", [])}
patched_psc = os.path.join(os.path.abspath(selinux_dir), "plat_service_contexts")
if os.path.isfile(patched_psc) and "system/etc/selinux/plat_service_contexts" not in existing_files:
    sys_part.setdefault("add_files", []).append({
        "path": "system/etc/selinux/plat_service_contexts",
        "source": patched_psc,
        "mode": "0644",
        "uid": 0,
        "gid": 0,
        "selinux": "u:object_r:service_contexts_file:s0",
    })
    existing_files.add("system/etc/selinux/plat_service_contexts")

nfc_mode = "ENABLED (source-built 140-method libnfc_nci_jni.so)"
if aosp_nfc_jni and os.path.isfile(aosp_nfc_jni):
    sys_part["delete_paths"] = [p for p in sys_part.get("delete_paths", []) if p != "system/app/NfcNci"]
    replaced_jni = False
    for entry in sys_part.get("add_files", []):
        if entry.get("path") == "system/lib/libnfc_nci_jni.so":
            entry["source"] = os.path.abspath(aosp_nfc_jni)
            replaced_jni = True
            break
    if not replaced_jni:
        sys_part.setdefault("add_files", []).append({
            "path": "system/lib/libnfc_nci_jni.so",
            "source": os.path.abspath(aosp_nfc_jni),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:system_lib_file:s0",
        })
        existing_files.add("system/lib/libnfc_nci_jni.so")
    nfc_mode = f"ENABLED (override: {os.path.basename(aosp_nfc_jni)})"

if aosp_nfc_apk and os.path.isfile(aosp_nfc_apk) and "system/app/NfcNci/NfcNci.apk" not in existing_files:
    sys_part.setdefault("add_files", []).append({
        "path": "system/app/NfcNci/NfcNci.apk",
        "source": os.path.abspath(aosp_nfc_apk),
        "mode": "0644",
        "uid": 0,
        "gid": 0,
        "selinux": "u:object_r:system_file:s0",
    })
    existing_files.add("system/app/NfcNci/NfcNci.apk")

marker = os.path.join(os.path.abspath(bridges_dir), ".gw_nfc_clean_jni")
open(marker, "w", encoding="utf-8").write("clean_aosp11_nfc_jni=1\n")
if "system/etc/.gw_nfc_clean_jni" not in existing_files:
    sys_part.setdefault("add_files", []).append({
        "path": "system/etc/.gw_nfc_clean_jni",
        "source": marker,
        "mode": "0644",
        "uid": 0,
        "gid": 0,
        "selinux": "u:object_r:system_file:s0",
    })
    existing_files.add("system/etc/.gw_nfc_clean_jni")

# Dynamically inject ALL pre-extracted X3 /system/reserve/<App>/lib/arm/*.so
manifest_path = os.path.join(os.path.abspath(bridges_dir), "reserve_libs", "manifest.txt")
injected = 0
if os.path.isfile(manifest_path):
    for line in open(manifest_path, "r", encoding="utf-8"):
        line = line.strip()
        if not line or "\t" not in line:
            continue
        app, so = line.split("\t", 1)
        for rel_d in (f"system/reserve/{app}/lib", f"system/reserve/{app}/lib/arm"):
            if rel_d not in existing_dirs:
                sys_part.setdefault("add_dirs", []).append({
                    "path": rel_d,
                    "mode": "0755",
                    "uid": 0,
                    "gid": 0,
                    "selinux": "u:object_r:system_file:s0",
                })
                existing_dirs.add(rel_d)
        rel_f = f"system/reserve/{app}/lib/arm/{so}"
        src_f = os.path.join(os.path.abspath(bridges_dir), "reserve_libs", app, "lib", "arm", so)
        if rel_f not in existing_files and os.path.isfile(src_f):
            sys_part.setdefault("add_files", []).append({
                "path": rel_f,
                "source": src_f,
                "mode": "0644",
                "uid": 0,
                "gid": 0,
                "selinux": "u:object_r:system_file:s0",
            })
            existing_files.add(rel_f)
            injected += 1

with open(dst_cfg, "w", encoding="utf-8") as fp:
    json.dump(cfg, fp, indent=2)
print(f"[OK] Wrote resolved X3 config -> {dst_cfg} (+{injected} reserve JNI .so, NFC={nfc_mode})")
PY

echo "========================================================================"
echo "STEP 5/6: Packing & verifying EROFS DSU images (system, system_ext, product)"
echo "========================================================================"
echo "--- [1/3] system.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition system \
    --src       "$SYS_SRC" \
    --out       "${OUT_DIR}/system.img"

echo "--- [2/3] system_ext.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition system_ext \
    --src       "$SEXT_SRC" \
    --out       "${OUT_DIR}/system_ext.img"

echo "--- [3/3] product.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition product \
    --src       "$PROD_SRC" \
    --out       "${OUT_DIR}/product.img"

echo "========================================================================"
echo "STEP 6/6: AVB hashtree+FEC footers + Dual fsck.erofs + Helpers + MANIFEST"
echo "========================================================================"
for part in system system_ext product; do
    img="${part}.img"
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${img}" "${part}" "$AOSP_SRC"
    sz="$(stat -c%s "${OUT_DIR}/${img}")"
    if [ $((sz % 4096)) -ne 0 ] || [ "$sz" -le 0 ]; then
        echo "[ERROR] ${img} size (${sz}) is not 4096-byte aligned!" >&2
        exit 1
    fi
    fsck.erofs --extract "${OUT_DIR}/${img}" >/dev/null
    if [ -x /usr/bin/fsck.erofs ] && [ "$(command -v fsck.erofs)" != "/usr/bin/fsck.erofs" ]; then
        /usr/bin/fsck.erofs --extract "${OUT_DIR}/${img}" >/dev/null
    fi
    echo "[PASS] ${img}: ${sz} B (4096-aligned, AVB hashtree+FEC verified, dual fsck.erofs OK)"
done

cp -f \
    "${X2_SHARED_DIR}/dsu_install_on_watch.sh" \
    "${SCRIPT_DIR}/install.sh" \
    "${X2_SHARED_DIR}/wipe_dsu.sh" \
    "${X2_SHARED_DIR}/reboot_to_dsu.sh" \
    "${X2_SHARED_DIR}/skip_oobe.sh" \
    "${X2_SHARED_DIR}/scripts/grab_hw_touch_logs.sh" \
    "${X2_SHARED_DIR}/scripts/gw_pair_log_recorder.sh" \
    "${OUT_DIR}/"
chmod +x \
    "${OUT_DIR}/dsu_install_on_watch.sh" \
    "${OUT_DIR}/install.sh" \
    "${OUT_DIR}/wipe_dsu.sh" \
    "${OUT_DIR}/reboot_to_dsu.sh" \
    "${OUT_DIR}/skip_oobe.sh" \
    "${OUT_DIR}/grab_hw_touch_logs.sh" \
    "${OUT_DIR}/gw_pair_log_recorder.sh"
if [ -f "${COMMON_DIR}/dsu_stage2_loopback.sh" ]; then
    cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
    chmod +x "${OUT_DIR}/dsu_stage2_loopback.sh"
fi

(
    cd "$OUT_DIR"
    sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
    cat > MANIFEST.env <<EOF
DONOR=oppo-watch-x3-cn-oww261-11-a.318
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww261-a318-stage2-v0.5.0
MILESTONE=STAGE2_COLOROS17_OWW261_A318_V048_AFE_RESYNC_BACKEND_RETRY
STATUS=STAGE2_OWW261_A318_V048_BUILT
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== OWW261 A.318 Stage-2 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
cat "${OUT_DIR}/MANIFEST.env"
