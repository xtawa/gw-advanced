#!/usr/bin/env bash
# Cross-compile and verify all 16 ARM32 (armeabi-v7a / Android 11 API 30) native
# shims and HAL bridges (3 shims + 5 Stage-1 bridges + 8 Stage-2 bridges) for
# China OPPO Watch X2 (OWW251) on Samsung Galaxy Watch Ultra (SM-L705F).
#
# Usage:
#   ./build_bridges.sh \
#     --oww-system  /path/to/oww251/system.img \
#     --out-dir     /path/to/scratch/build/out \
#     [--aosp-src   /home/antigravity/twrp_build/src] \
#     [--vendor-root /path/to/l705f/vendor/root] \
#     [--no-tests]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
OWW_SYSTEM=""
AOSP_SRC="/home/antigravity/twrp_build/src"
OUT_DIR=""
VENDOR_ROOT=""
AOSP_BT_LIB="${AOSP_LIBBLUETOOTH:-}"
RUN_QEMU_TESTS=1
ENABLE_RADIO=0

while [ $# -gt 0 ]; do
    case "$1" in
        --oww-system)   OWW_SYSTEM="$2"; shift 2 ;;
        --aosp-src)     AOSP_SRC="$2"; shift 2 ;;
        --out-dir)      OUT_DIR="$2"; shift 2 ;;
        --vendor-root)  VENDOR_ROOT="$2"; shift 2 ;;
        --aosp-bt-lib)  AOSP_BT_LIB="$2"; shift 2 ;;
        --no-tests)     RUN_QEMU_TESTS=0; shift ;;
        --enable-radio) ENABLE_RADIO=1; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$OWW_SYSTEM" ] || [ -z "$OUT_DIR" ]; then
    echo "Usage: $0 --oww-system <system.img> --out-dir <dir> [--aosp-src <src>] [--vendor-root <dir>] [--aosp-bt-lib <libbluetooth.so>] [--no-tests]" >&2
    exit 2
fi

if [ -z "$AOSP_BT_LIB" ]; then
    for cand in \
        "$(dirname "$OUT_DIR")/aosp11_bt/libbluetooth_aosp11.so" \
        "$(dirname "$(dirname "$OUT_DIR")")/aosp11_bt/libbluetooth_aosp11.so" \
        "$SCRIPT_DIR/aosp11_bt/libbluetooth_aosp11.so"; do
        if [ -f "$cand" ]; then
            AOSP_BT_LIB="$cand"
            break
        fi
    done
fi
if [ -z "$AOSP_BT_LIB" ] || [ ! -f "$AOSP_BT_LIB" ]; then
    echo "[ERROR] Missing stock AOSP Android 11 ARM32 libbluetooth.so (--aosp-bt-lib or AOSP_LIBBLUETOOTH)." >&2
    echo "        Extract /system/lib/libbluetooth.so from AOSP 11 ARM32 GSI (e.g. system-roar-arm-ab-vanilla.img.xz)." >&2
    exit 1
fi

CLANG_BIN="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/bin"
CLANG="$CLANG_BIN/clang"
CLANGPP="$CLANG_BIN/clang++"
HIDL_GEN="$AOSP_SRC/out/soong/host/linux-x86/bin/hidl-gen"
RT_BUILTINS="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/lib64/clang/12.0.7/lib/linux/libclang_rt.builtins-arm-android.a"
CLANG_INC="$AOSP_SRC/prebuilts/clang/host/linux-x86/clang-r416183b1/lib64/clang/12.0.7/include"

CRT_SO_BEG="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtbegin_so/android_arm_armv7-a-neon/crtbegin_so.o"
CRT_SO_END="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtend_so/android_arm_armv7-a-neon/obj/bionic/libc/arch-common/bionic/crtend_so.o"
CRT_EXE_BEG="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtbegin_dynamic/android_arm_armv7-a-neon/crtbegin_dynamic.o"
CRT_EXE_END="$AOSP_SRC/out/soong/.intermediates/bionic/libc/crtend_android/android_arm_armv7-a-neon/obj/bionic/libc/arch-common/bionic/crtend.o"

WORK="$OUT_DIR/work"
SYSROOT="$WORK/sysroot"
GEN="$WORK/gen_headers"
GEN_AUDIO7="$WORK/gen_audio7_src"
GEN_LMVIB="$WORK/gen_lmvib_src"
OBJ="$WORK/obj"
OBJ_AUDIO7="$OBJ/audio7"
OBJ_LMVIB="$OBJ/lmvib"
BIN_OUT="$OUT_DIR/bin"
LIB_OUT="$OUT_DIR/lib"

mkdir -p "$SYSROOT/lib" "$SYSROOT/bin" "$GEN" "$GEN_AUDIO7" "$GEN_LMVIB" "$OBJ" "$OBJ_AUDIO7" "$OBJ_LMVIB" "$BIN_OUT" "$LIB_OUT"

echo "=== [1/5] Staging OWW251 ARM32 link sysroot from $OWW_SYSTEM ==="
LINK_LIBS=(
    libc++.so liblog.so libutils.so libcutils.so libbase.so libhidlbase.so
    libbinder.so libbinder_ndk.so libnativewindow.so libsync.so libdrm.so
    libfmq.so libvintf.so libtinyxml2.so libz.so libhardware.so libcrypto.so
    libandroid_runtime_lazy.so libvndksupport.so libui.so libgralloctypes.so
    libhidl-gen-utils.so libselinux.so libpcre2.so libpackagelistparser.so
    libprocessgroup.so libcgrouprc.so libjsoncpp.so libbacktrace.so libbacktracenative.so
    libunwindstack.so liblzma.so libdexfile_support.so libhidlmemory.so
    libchrome.so libstatslog.so libaaudio.so libaaudio_internal.so
    libaudioclient.so libaudiofoundation.so libaudiomanager.so libaudiopolicy.so
    libaudioutils.so libevent.so libmedia_helper.so libmediametrics.so
    libmediautils.so libnblog.so libprotobuf-cpp-lite.so libspeexresampler.so
    libvibrator.so libsensor.so libnfc-nci.so capture_state_listener-aidl-V1-cpp.so
    android.hidl.memory@1.0.so
    android.hidl.safe_union@1.0.so
    android.hidl.token@1.0.so
    android.hidl.token@1.0-utils.so
    android.hardware.audio.common@5.0.so
    android.hardware.bluetooth@1.0.so
    android.hardware.bluetooth@1.1.so
    android.hardware.bluetooth.a2dp@1.0.so
    android.hardware.bluetooth.audio@2.0.so
    android.hardware.graphics.bufferqueue@1.0.so
    android.hardware.media@1.0.so
    android.hardware.graphics.allocator@2.0.so
    android.hardware.graphics.allocator@3.0.so
    android.hardware.graphics.allocator@4.0.so
    android.hardware.graphics.mapper@2.0.so
    android.hardware.graphics.mapper@2.1.so
    android.hardware.graphics.mapper@3.0.so
    android.hardware.graphics.mapper@4.0.so
    android.hardware.graphics.composer@2.1.so
    android.hardware.graphics.composer@2.2.so
    android.hardware.graphics.composer@2.3.so
    android.hardware.graphics.common@1.0.so
    android.hardware.graphics.common@1.1.so
    android.hardware.graphics.common@1.2.so
    android.hardware.graphics.common-V1-ndk_platform.so
    android.hardware.keymaster@3.0.so
    android.hardware.keymaster@4.0.so
    android.hardware.health@1.0.so
    android.hardware.health@2.0.so
    android.hardware.health@2.1.so
    android.hardware.sensors@1.0.so
    android.hardware.sensors@2.0.so
    android.hardware.sensors@2.1.so
    android.hardware.audio@6.0.so
    android.hardware.audio.common@6.0.so
    android.hardware.audio.effect@6.0.so
    android.hardware.wifi@1.0.so
    android.hardware.wifi@1.1.so
    android.hardware.wifi@1.2.so
    android.hardware.wifi@1.3.so
    android.hardware.wifi@1.4.so
    android.hardware.wifi.supplicant@1.0.so
    android.hardware.wifi.supplicant@1.1.so
    android.hardware.wifi.supplicant@1.2.so
    android.hardware.wifi.supplicant@1.3.so
    android.hardware.light@2.0.so
    android.hardware.gatekeeper@1.0.so
    android.hardware.nfc@1.0.so
    android.hardware.nfc@1.1.so
    android.hardware.nfc@1.2.so
    android.hardware.thermal@1.0.so
    android.hardware.thermal@1.1.so
    android.hardware.thermal@2.0.so
)
if [ "$ENABLE_RADIO" -eq 1 ]; then
    LINK_LIBS+=(
        android.hardware.radio@1.0.so
        android.hardware.radio@1.1.so
        android.hardware.radio@1.2.so
        android.hardware.radio@1.3.so
        android.hardware.radio@1.4.so
        android.hardware.radio.config@1.0.so
        android.hardware.radio.config@1.1.so
        android.hardware.radio.config@1.2.so
    )
fi
for lib in "${LINK_LIBS[@]}"; do
    if [ ! -s "$SYSROOT/lib/$lib" ]; then
        debugfs -R "dump /system/lib/$lib $SYSROOT/lib/$lib" "$OWW_SYSTEM" >/dev/null 2>&1 || true
        if [ ! -s "$SYSROOT/lib/$lib" ]; then
            debugfs -R "dump /system/apex/com.android.vndk.current/lib/$lib $SYSROOT/lib/$lib" "$OWW_SYSTEM" >/dev/null 2>&1 || true
        fi
    fi
done
if [ ! -s "$SYSROOT/lib/libstatssocket.so" ]; then
    debugfs -R "dump /system/apex/com.android.os.statsd/lib/libstatssocket.so $SYSROOT/lib/libstatssocket.so" "$OWW_SYSTEM" >/dev/null 2>&1 || true
fi
for lib in libc.so libm.so libdl.so libdl_android.so ld-android.so; do
    if [ ! -s "$SYSROOT/lib/$lib" ]; then
        debugfs -R "dump /system/apex/com.android.runtime/lib/bionic/$lib $SYSROOT/lib/$lib" "$OWW_SYSTEM" >/dev/null 2>&1 || true
    fi
done
if [ ! -s "$SYSROOT/bin/linker" ]; then
    debugfs -R "dump /system/apex/com.android.runtime/bin/linker $SYSROOT/bin/linker" "$OWW_SYSTEM" >/dev/null 2>&1
    chmod +x "$SYSROOT/bin/linker"
fi

echo "=== [2/5] Generating HIDL C++ headers & audio@7.0 client proxy sources via hidl-gen ==="
RFLAGS="-r android.hardware:$AOSP_SRC/hardware/interfaces -r android.hidl:$AOSP_SRC/system/libhidl/transport"
for pkg in \
    android.hidl.base@1.0 \
    android.hidl.manager@1.0 \
    android.hidl.manager@1.1 \
    android.hidl.manager@1.2 \
    android.hidl.safe_union@1.0 \
    android.hardware.graphics.common@1.0 \
    android.hardware.graphics.common@1.1 \
    android.hardware.graphics.common@1.2 \
    android.hardware.graphics.allocator@4.0 \
    android.hardware.graphics.mapper@4.0 \
    android.hardware.graphics.composer@2.1 \
    android.hardware.graphics.composer@2.2 \
    android.hardware.graphics.composer@2.3 \
    android.hardware.keymaster@4.0 \
    android.hardware.health@1.0 \
    android.hardware.health@2.0 \
    android.hardware.health@2.1 \
    android.hardware.sensors@1.0 \
    android.hardware.sensors@2.0 \
    android.hardware.sensors@2.1 \
    android.hardware.audio.common@6.0 \
    android.hardware.audio.common@7.0 \
    android.hardware.audio.effect@6.0 \
    android.hardware.audio.effect@7.0 \
    android.hardware.audio@6.0 \
    android.hardware.audio@7.0 \
    android.hardware.wifi@1.0 \
    android.hardware.wifi@1.1 \
    android.hardware.wifi@1.2 \
    android.hardware.wifi@1.3 \
    android.hardware.wifi@1.4 \
    android.hardware.wifi.supplicant@1.0 \
    android.hardware.wifi.supplicant@1.1 \
    android.hardware.wifi.supplicant@1.2 \
    android.hardware.wifi.supplicant@1.3 \
    android.hardware.light@2.0 \
    android.hardware.gatekeeper@1.0 \
    android.hardware.nfc@1.0 \
    android.hardware.nfc@1.1 \
    android.hardware.nfc@1.2 \
    android.hardware.thermal@1.0 \
    android.hardware.thermal@1.1 \
    android.hardware.thermal@2.0; do
    "$HIDL_GEN" -o "$GEN" -L c++-headers $RFLAGS "$pkg"
done
if [ "$ENABLE_RADIO" -eq 1 ]; then
    for pkg in \
        android.hardware.radio@1.0 \
        android.hardware.radio@1.1 \
        android.hardware.radio@1.2 \
        android.hardware.radio@1.3 \
        android.hardware.radio@1.4 \
        android.hardware.radio.config@1.0 \
        android.hardware.radio.config@1.1 \
        android.hardware.radio.config@1.2; do
        "$HIDL_GEN" -o "$GEN" -L c++-headers $RFLAGS "$pkg"
    done
fi

# Generate C++ proxy/stub sources for HIDL audio@7.0 + audio.common@7.0 so audio60_bridge
# compiles cleanly against OWW251's Android 11 libhidlbase.so with zero /vendor/lib deps.
for pkg in android.hardware.audio.common@7.0 android.hardware.audio@7.0; do
    "$HIDL_GEN" -o "$GEN_AUDIO7" -L c++-sources $RFLAGS "$pkg"
done

# Generate C++ headers + stub sources for OPPO vendor.oppo.hardware.lmvibrator@1.0
# so light20_bridge also hosts ILinearMotorVibrator/default -> SM-L705F CS40L26.
LMVIB_RFLAGS="-r vendor.oppo.hardware:$SCRIPT_DIR/hal_bridges/light_bridge/hidl/vendor/oppo/hardware $RFLAGS"
"$HIDL_GEN" -o "$GEN" -L c++-headers $LMVIB_RFLAGS vendor.oppo.hardware.lmvibrator@1.0
"$HIDL_GEN" -o "$GEN_LMVIB" -L c++-sources $LMVIB_RFLAGS vendor.oppo.hardware.lmvibrator@1.0

C_BASE_FLAGS=(
    --target=armv7a-linux-androideabi30
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp
    -fPIC -O2 -Wall -Wextra
    -nostdinc
    -isystem "$AOSP_SRC/bionic/libc/include"
    -isystem "$AOSP_SRC/bionic/libc/kernel/uapi"
    -isystem "$AOSP_SRC/bionic/libc/kernel/uapi/asm-arm"
    -isystem "$AOSP_SRC/bionic/libc/kernel/android/uapi"
    -isystem "$CLANG_INC"
)

CXX_BASE_FLAGS=(
    --target=armv7a-linux-androideabi30
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp
    -std=c++17 -fPIC -O2 -Wall -Wextra -Wno-inconsistent-missing-override -Wno-deprecated-copy
    -fno-exceptions -fno-rtti
    -nostdinc++ -nostdinc
    -isystem "$AOSP_SRC/external/libcxx/include"
    -isystem "$AOSP_SRC/bionic/libc/include"
    -isystem "$AOSP_SRC/bionic/libc/kernel/uapi"
    -isystem "$AOSP_SRC/bionic/libc/kernel/uapi/asm-arm"
    -isystem "$AOSP_SRC/bionic/libc/kernel/android/uapi"
    -isystem "$CLANG_INC"
    -I"$GEN"
    -I"$AOSP_SRC/system/libhidl/base/include"
    -I"$AOSP_SRC/system/libhidl/transport/include"
    -I"$AOSP_SRC/system/libhwbinder/include"
    -I"$AOSP_SRC/system/libfmq/include"
    -I"$AOSP_SRC/system/libfmq/base"
    -I"$AOSP_SRC/system/core/libutils/include"
    -I"$AOSP_SRC/system/core/libcutils/include"
    -I"$AOSP_SRC/system/core/libsync/include"
    -I"$AOSP_SRC/system/core/include"
    -I"$AOSP_SRC/system/libbase/include"
    -I"$AOSP_SRC/system/logging/liblog/include"
    -I"$AOSP_SRC/frameworks/native/include"
    -I"$AOSP_SRC/frameworks/native/libs/binder/ndk/include_ndk"
    -I"$AOSP_SRC/frameworks/native/libs/binder/ndk/include_platform"
    -I"$AOSP_SRC/frameworks/native/libs/binder/include"
    -I"$AOSP_SRC/external/libdrm"
    -I"$AOSP_SRC/external/libdrm/include"
    -I"$AOSP_SRC/external/libdrm/include/drm"
    -I"$AOSP_SRC/external/boringssl/src/include"
)

echo "=== [3/5] Compiling 4 LLNDK/VINTF shims + 5 Stage-1 + 8 Stage-2 HAL bridges ==="

# --- Shims (4) ---
"$CLANG" "${C_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/shims/libbinder_ndk_shim.c" -o "$OBJ/libbinder_ndk_shim.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libbinder_ndk.so \
    -Wl,--version-script="$SCRIPT_DIR/shims/libbinder_ndk_shim.map" \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libbinder_ndk_shim.o" \
    -L"$SYSROOT/lib" -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libbinder_ndk.so"
python3 "$SCRIPT_DIR/shims/patch_soname.py" "$SYSROOT/lib/libbinder_ndk.so" "$LIB_OUT/libbinder_nd0.so" libbinder_ndk.so libbinder_nd0.so

"$CLANG" "${C_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/shims/libnativewindow_shim.c" -o "$OBJ/libnativewindow_shim.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libnativewindow.so \
    -Wl,--version-script="$SCRIPT_DIR/shims/libnativewindow_shim.map" \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libnativewindow_shim.o" \
    -L"$SYSROOT/lib" -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libnativewindow.so"
python3 "$SCRIPT_DIR/shims/patch_soname.py" "$SYSROOT/lib/libnativewindow.so" "$LIB_OUT/libnativewindo0.so" libnativewindow.so libnativewindo0.so

"$CLANG" "${C_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/shims/libapexsupport_shim.c" -o "$OBJ/libapexsupport_shim.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libapexsupport.so \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libapexsupport_shim.o" \
    -L"$SYSROOT/lib" -lc -ldl "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libapexsupport.so"

"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/shims/libvintf_compat.cpp" -o "$OBJ/libvintf_compat.o"
"$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libvintf_compat.so -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libvintf_compat.o" \
    -L"$SYSROOT/lib" -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libvintf_compat.so"

# 5. libbacktrac0.so bootconfig compatibility shim for Android 11 init/ueventd
#    Leaves stock /system/lib/libbacktrace.so 100% untouched (required by com.android.art APEX!)
#    and redirects ONLY /system/bin/init DT_NEEDED[0] (equal-length 1-byte .dynstr edit).
if [ ! -s "$SYSROOT/bin/init" ]; then
    debugfs -R "dump /system/bin/init $SYSROOT/bin/init" "$OWW_SYSTEM" >/dev/null 2>&1
    chmod 0755 "$SYSROOT/bin/init"
fi
python3 "$SCRIPT_DIR/shims/patch_soname.py" "$SYSROOT/bin/init" "$BIN_OUT/init" libbacktrace.so libbacktrac0.so
chmod 0755 "$BIN_OUT/init"
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/shims/libbacktrace_bootconfig_shim.cpp" -o "$OBJ/libbacktrace_bootconfig_shim.o"
"$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libbacktrac0.so -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libbacktrace_bootconfig_shim.o" \
    -Wl,--no-as-needed -L"$SYSROOT/lib" -lbacktrace -Wl,--as-needed \
    -L"$SYSROOT/lib" -lbase -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libbacktrac0.so"
rm -f "$LIB_OUT/libbacktrace.so"

# 6. libbluetooth.so ABI adapter shim -> AOSP 11 Fluoride (libbluetoot0.so)
#    Replaces OPPO's BES2700-eRPC-over-HCI stack so standard HCI brings up
#    Samsung SM-L705F SCSC WLBT Bluetooth 5.3 + BLE while keeping Bluetooth-oppo.apk.
"$CLANG" "${C_BASE_FLAGS[@]}" \
    -I"$AOSP_SRC/system/logging/liblog/include" \
    -c "$SCRIPT_DIR/shims/libbluetooth_shim.c" -o "$OBJ/libbluetooth_shim.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libbluetooth.so \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libbluetooth_shim.o" \
    -L"$SYSROOT/lib" -llog -lc -ldl "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libbluetooth.so"
python3 "$SCRIPT_DIR/shims/patch_soname.py" "$AOSP_BT_LIB" "$LIB_OUT/libbluetoot0.so" libbluetooth.so libbluetoot0.so
python3 "$SCRIPT_DIR/shims/patch_ble_public_adv.py" "$LIB_OUT/libbluetoot0.so"

# 7. Patch OWW251 libstagefright.so so MediaCodecList continues past absent Android 16 OMX to Codec2
debugfs -R "dump /system/lib/libstagefright.so $WORK/libstagefright_orig.so" "$OWW_SYSTEM" >/dev/null
python3 "$SCRIPT_DIR/shims/patch_stagefright_codec2.py" "$WORK/libstagefright_orig.so" "$LIB_OUT/libstagefright.so"

# 7b. Patch OWW251 libsensorservice.so to bypass OPPO FusionLight::process() div-by-zero (inf lux)
debugfs -R "dump /system/lib/libsensorservice.so $WORK/libsensorservice_orig.so" "$OWW_SYSTEM" >/dev/null
python3 "$SCRIPT_DIR/shims/patch_sensorservice_fusionlight.py" "$WORK/libsensorservice_orig.so" "$LIB_OUT/libsensorservice.so"

# 7c. Patch OWW251 mediaswcodec libcodec2_soft_avcdec.so initial output.delay 8 -> 16
#     Fixes Codec2 pipeline deadlock on VUI bitstream_restriction=0 H.264 MP4s (HeyRelax gl.mp4, HeyOxygen MP.mp4)
debugfs -R "dump /system/apex/com.android.media.swcodec/lib/libcodec2_soft_avcdec.so $WORK/libcodec2_soft_avcdec_orig.so" "$OWW_SYSTEM" >/dev/null
python3 "$SCRIPT_DIR/shims/patch_swcodec_avc_delay.py" "$WORK/libcodec2_soft_avcdec_orig.so" "$LIB_OUT/libcodec2_soft_avcdec.so"

# 8. libion.so -> /dev/dma_heap/system compatibility shim for Linux 6.1 GKI (C2AllocatorIon)
"$CLANG" "${C_BASE_FLAGS[@]}" \
    -I"$AOSP_SRC/system/logging/liblog/include" \
    -c "$SCRIPT_DIR/shims/libion_dmabuf.c" -o "$OBJ/libion_dmabuf.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libion.so \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libion_dmabuf.o" \
    -L"$SYSROOT/lib" -llog -lc -lm -ldl "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libion.so"

# 9. libnfc_nci_jni.so -> direct donor libnfc-nci.so (HIDL nfc@1.2 -> SM-L705F AIDL INfc, 0 eRPC)
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" \
    -I"$AOSP_SRC/libnativehelper/include_jni" \
    -I"$AOSP_SRC/libnativehelper/include" \
    -c "$SCRIPT_DIR/hal_bridges/nfc_bridge/nfc_nci_jni_bridge.cpp" -o "$OBJ/nfc_nci_jni_bridge.o"
"$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libnfc_nci_jni.so \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/nfc_nci_jni_bridge.o" \
    -L"$SYSROOT/lib" -lnfc-nci -llog -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libnfc_nci_jni.so"

# 9b. libqti_performance.so -> zero-IPC no-op JNI shim (eliminates ~955/160s QTI IPerf/IIop
#     hwservicemanager lookups & ANDR-PERF-CLIENT-SYS log spam on Exynos W1000)
"$CLANG" "${C_BASE_FLAGS[@]}" \
    -I"$AOSP_SRC/libnativehelper/include_jni" \
    -I"$AOSP_SRC/libnativehelper/include" \
    -c "$SCRIPT_DIR/shims/libqti_performance_noop.c" -o "$OBJ/libqti_performance_noop.o"
"$CLANG" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
    -Wl,-soname,libqti_performance.so \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_SO_BEG" "$OBJ/libqti_performance_noop.o" \
    -L"$SYSROOT/lib" -lc "$RT_BUILTINS" "$CRT_SO_END" \
    -o "$LIB_OUT/libqti_performance.so"

# Helper to link ARM32 Android 11 PIE executables
link_exe() {
    local obj="$1"
    local out="$2"
    shift 2
    "$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -pie \
        -Wl,--dynamic-linker=/system/bin/linker \
        -Wl,--hash-style=gnu -Wl,--no-undefined \
        "$CRT_EXE_BEG" "$obj" \
        -L"$LIB_OUT" -L"$SYSROOT/lib" "$@" \
        -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_EXE_END" \
        -o "$out"
}

# --- Stage-1 Bridges (5) ---
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/allocator_bridge/allocator_bridge.cpp" -o "$OBJ/allocator_bridge.o"
link_exe "$OBJ/allocator_bridge.o" "$BIN_OUT/android.hardware.graphics.allocator@4.0-service.bridge" \
    -l:android.hardware.graphics.allocator@4.0.so \
    -l:android.hardware.graphics.mapper@4.0.so \
    -lhidlbase -lbinder_ndk -lcutils -lutils -llog

"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/composer_drm_bridge/composer_drm_bridge.cpp" -o "$OBJ/composer_drm_bridge.o"
link_exe "$OBJ/composer_drm_bridge.o" "$BIN_OUT/android.hardware.graphics.composer@2.1-service.bridge" \
    -l:android.hardware.graphics.composer@2.3.so \
    -l:android.hardware.graphics.composer@2.2.so \
    -l:android.hardware.graphics.composer@2.1.so \
    -l:android.hardware.graphics.common@1.2.so \
    -l:android.hardware.graphics.common@1.1.so \
    -l:android.hardware.graphics.common@1.0.so \
    -l:android.hardware.graphics.mapper@4.0.so \
    -lhidlbase -lbinder_ndk -lfmq -ldrm -lsync -lcutils -lutils -llog

"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/keymaster_soft/keymaster4_soft_service.cpp" -o "$OBJ/keymaster4_soft.o"
link_exe "$OBJ/keymaster4_soft.o" "$BIN_OUT/android.hardware.keymaster@4.0-service.soft" \
    -l:android.hardware.keymaster@4.0.so \
    -lhidlbase -lcrypto -lutils -llog

"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/health_bridge/health21_bridge_service.cpp" -o "$OBJ/health21_bridge.o"
link_exe "$OBJ/health21_bridge.o" "$BIN_OUT/android.hardware.health@2.1-service.bridge" \
    -l:android.hardware.health@2.1.so \
    -l:android.hardware.health@2.0.so \
    -l:android.hardware.health@1.0.so \
    -lhidlbase -lcrypto -lutils -llog

"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/dcc_stub/dccservice_stub.cpp" -o "$OBJ/dccservice_stub.o"
link_exe "$OBJ/dccservice_stub.o" "$BIN_OUT/dccservice_stub" \
    -lsensor -lbinder -lutils -llog

# --- Stage-2 Bridges (8) ---

# 6. HIDL light@2.0 + vendor.oppo.hardware.lmvibrator@1.0 -> AIDL ILights V2 + CS40L26 IVibrator/ISehVibrator
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -Wno-unused-parameter \
    -c "$GEN_LMVIB/vendor/oppo/hardware/lmvibrator/1.0/LinearMotorVibratorAll.cpp" \
    -o "$OBJ_LMVIB/LinearMotorVibratorAll.o"
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/light_bridge/light20_bridge_service.cpp" -o "$OBJ/light20_bridge.o"
"$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -pie \
    -Wl,--dynamic-linker=/system/bin/linker \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_EXE_BEG" "$OBJ/light20_bridge.o" "$OBJ_LMVIB/LinearMotorVibratorAll.o" \
    -L"$LIB_OUT" -L"$SYSROOT/lib" \
    -l:android.hardware.light@2.0.so \
    -lhidlbase -lbinder_ndk -lcutils -lutils -llog \
    -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_EXE_END" \
    -o "$BIN_OUT/android.hardware.light@2.0-service.bridge"

# 7. HIDL gatekeeper@1.0 -> AIDL IGatekeeper V1
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/gatekeeper_bridge/gatekeeper10_bridge_service.cpp" -o "$OBJ/gatekeeper10_bridge.o"
link_exe "$OBJ/gatekeeper10_bridge.o" "$BIN_OUT/android.hardware.gatekeeper@1.0-service.bridge" \
    -l:android.hardware.gatekeeper@1.0.so \
    -lhidlbase -lbinder_ndk -lutils -llog

# 8. HIDL nfc@1.2 -> AIDL INfc V1
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/nfc_bridge/nfc12_bridge_service.cpp" -o "$OBJ/nfc12_bridge.o"
link_exe "$OBJ/nfc12_bridge.o" "$BIN_OUT/android.hardware.nfc@1.2-service.bridge" \
    -l:android.hardware.nfc@1.2.so \
    -l:android.hardware.nfc@1.1.so \
    -l:android.hardware.nfc@1.0.so \
    -lhidlbase -lbinder_ndk -lcutils -lutils -llog

# 9. HIDL thermal@2.0 (+ @1.0) -> Linux thermal_zone/battery/cooling sysfs
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/thermal_bridge/thermal20_bridge_service.cpp" -o "$OBJ/thermal20_bridge.o"
link_exe "$OBJ/thermal20_bridge.o" "$BIN_OUT/android.hardware.thermal@2.0-service.bridge" \
    -l:android.hardware.thermal@2.0.so \
    -l:android.hardware.thermal@1.0.so \
    -lhidlbase -lutils -llog

# 10. HIDL sensors@2.1 (+ @2.0) -> AIDL ISensors V3 multihal (memfd 96 B Event FMQ)
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/sensors_bridge/sensors21_bridge_service.cpp" -o "$OBJ/sensors21_bridge.o"
link_exe "$OBJ/sensors21_bridge.o" "$BIN_OUT/android.hardware.sensors@2.1-service.bridge" \
    -l:android.hardware.sensors@2.1.so \
    -l:android.hardware.sensors@2.0.so \
    -l:android.hardware.sensors@1.0.so \
    -lhidlbase -lbinder_ndk -lfmq -lcutils -lutils -llog

# 11. HIDL audio@6.0 -> HIDL audio@7.0 (compile generated audio@7.0 + audio.common@7.0 proxy objects)
AUDIO7_SRCS=(
    "$GEN_AUDIO7/android/hardware/audio/common/7.0/types.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/types.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/DeviceAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/DevicesFactoryAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/PrimaryDeviceAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/StreamAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/StreamInAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/StreamOutAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/StreamOutCallbackAll.cpp"
    "$GEN_AUDIO7/android/hardware/audio/7.0/StreamOutEventCallbackAll.cpp"
)
AUDIO7_OBJS=()
for src in "${AUDIO7_SRCS[@]}"; do
    rel="$(echo "$src" | sed "s|$GEN_AUDIO7/android/hardware/audio/||; s|/|_|g; s|\.cpp$|.o|")"
    obj="$OBJ_AUDIO7/$rel"
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
        "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -Wno-unused-parameter -c "$src" -o "$obj"
    fi
    AUDIO7_OBJS+=("$obj")
done
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/audio_bridge/audio60_bridge_service.cpp" -o "$OBJ/audio60_bridge.o"
"$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -pie \
    -Wl,--dynamic-linker=/system/bin/linker \
    -Wl,--hash-style=gnu -Wl,--no-undefined \
    "$CRT_EXE_BEG" "$OBJ/audio60_bridge.o" "${AUDIO7_OBJS[@]}" \
    -L"$LIB_OUT" -L"$SYSROOT/lib" \
    -l:android.hardware.audio@6.0.so \
    -l:android.hardware.audio.common@6.0.so \
    -l:android.hardware.audio.effect@6.0.so \
    -lhidlbase -lcutils -lutils -llog \
    -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_EXE_END" \
    -o "$BIN_OUT/android.hardware.audio@6.0-service.bridge"

# 12. HIDL wifi@1.4 -> AIDL IWifi V3
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/wifi_bridge/wifi14_bridge_service.cpp" -o "$OBJ/wifi14_bridge.o"
link_exe "$OBJ/wifi14_bridge.o" "$BIN_OUT/android.hardware.wifi@1.4-service.bridge" \
    -l:android.hardware.wifi@1.4.so \
    -l:android.hardware.wifi@1.3.so \
    -l:android.hardware.wifi@1.2.so \
    -l:android.hardware.wifi@1.1.so \
    -l:android.hardware.wifi@1.0.so \
    -lhidlbase -lbinder_ndk -lutils -llog

# 13. HIDL wifi.supplicant@1.3 -> AIDL ISupplicant V4
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/supplicant_bridge/supplicant13_bridge_service.cpp" -o "$OBJ/supplicant13_bridge.o"
link_exe "$OBJ/supplicant13_bridge.o" "$BIN_OUT/android.hardware.wifi.supplicant@1.3-service.bridge" \
    -l:android.hardware.wifi.supplicant@1.3.so \
    -l:android.hardware.wifi.supplicant@1.2.so \
    -l:android.hardware.wifi.supplicant@1.1.so \
    -l:android.hardware.wifi.supplicant@1.0.so \
    -lhidlbase -lbinder_ndk -lcutils -lutils -llog

# 14. Virtual bezel enhancer daemon (right-semicircle filter + global uinput scroll/rotary + UDP 47321)
"$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/bezel_daemon/gw_bezel_daemon.cpp" -o "$OBJ/gw_bezel_daemon.o"
link_exe "$OBJ/gw_bezel_daemon.o" "$BIN_OUT/gw_bezel_daemon" \
    -llog

# 15. Optional X3-only HIDL radio@1.4 + radio.config@1.1 -> SM-L705F AIDL Radio V2 (eSIM + Telephony)
if [ "$ENABLE_RADIO" -eq 1 ]; then
    "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -Wno-unused-parameter \
        -I"$SCRIPT_DIR/hal_bridges/radio_bridge" \
        -c "$SCRIPT_DIR/hal_bridges/radio_bridge/radio14_bridge_service.cpp" -o "$OBJ/radio14_bridge.o"
    link_exe "$OBJ/radio14_bridge.o" "$BIN_OUT/android.hardware.radio@1.4-service.bridge" \
        -l:android.hardware.radio@1.4.so \
        -l:android.hardware.radio@1.3.so \
        -l:android.hardware.radio@1.2.so \
        -l:android.hardware.radio@1.1.so \
        -l:android.hardware.radio@1.0.so \
        -l:android.hardware.radio.config@1.2.so \
        -l:android.hardware.radio.config@1.1.so \
        -l:android.hardware.radio.config@1.0.so \
        -lhidlbase -lbinder_ndk -lcutils -lutils -llog
fi

echo "=== Built Artifacts (shims + bridge/daemon binaries, enable_radio=${ENABLE_RADIO}) ==="
ls -lh "$LIB_OUT" "$BIN_OUT"

if [ "$RUN_QEMU_TESTS" -eq 1 ] && command -v qemu-arm-static >/dev/null 2>&1; then
    echo "=== [4/5] Running ARM32 --self-test verification on all 14 bridges/daemons under qemu-arm-static ==="
    QROOT="$WORK/qemu_test_root"
    rm -rf "$QROOT"
    mkdir -p "$QROOT/system/bin" "$QROOT/system/lib" "$QROOT/tmp"
    cp "$SYSROOT/bin/linker" "$QROOT/system/bin/linker"
    cp "$SYSROOT/lib/"*.so "$QROOT/system/lib/"
    cp "$LIB_OUT/"*.so "$QROOT/system/lib/"

    # QEMU-only helper (NEVER installed in DSU image): stubs android::ProcessState::self()
    # returning empty sp<ProcessState> so Parcel::writeObject(BINDER_TYPE_FD) does not abort
    # opening /dev/binder inside offline qemu-arm-static.
    cat > "$WORK/qemu_mock_procstate.cpp" <<'EOF'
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
}  // namespace android
EOF
    "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$WORK/qemu_mock_procstate.cpp" -o "$OBJ/qemu_mock_procstate.o"
    "$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
        -Wl,-soname,libqemu_mock_procstate.so -Wl,--hash-style=gnu -Wl,--no-undefined \
        "$CRT_SO_BEG" "$OBJ/qemu_mock_procstate.o" \
        -L"$SYSROOT/lib" -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
        -o "$QROOT/system/lib/libqemu_mock_procstate.so"

    # QEMU-only helper for dccservice_stub --self-test (NEVER installed in DSU image):
    # Parcel::writeInterfaceToken/enforceInterface invoke IPCThreadState::self() ->
    # ProcessState::self() -> /dev/binder. Provide a RefBase-backed zeroed dummy
    # ProcessState so full real libbinder parcel encoding/decoding runs offline.
    cat > "$WORK/qemu_mock_dcc_ps.cpp" <<'EOF'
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
    if (!s) {
        s = new FakeProcessState();
    }
    // Caller owns the returned sp<ProcessState> reference.
    s->incStrong(nullptr);
    return s;
}
ProcessState::SpDummy ProcessState::self() { return SpDummy(getFake()); }
ProcessState::SpDummy ProcessState::selfOrNull() { return SpDummy(getFake()); }
}  // namespace android
EOF
    "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$WORK/qemu_mock_dcc_ps.cpp" -o "$OBJ/qemu_mock_dcc_ps.o"
    "$CLANGPP" --target=armv7a-linux-androideabi30 -fuse-ld=lld -nostdlib -shared \
        -Wl,-soname,libqemu_mock_dcc_ps.so -Wl,--hash-style=gnu -Wl,--no-undefined \
        "$CRT_SO_BEG" "$OBJ/qemu_mock_dcc_ps.o" \
        -L"$SYSROOT/lib" -lutils -lc++ -lc -ldl -lm "$RT_BUILTINS" "$CRT_SO_END" \
        -o "$QROOT/system/lib/libqemu_mock_dcc_ps.so"

    QEMU_BINS=(
        android.hardware.graphics.allocator@4.0-service.bridge
        android.hardware.graphics.composer@2.1-service.bridge
        android.hardware.keymaster@4.0-service.soft
        android.hardware.health@2.1-service.bridge
        dccservice_stub
        android.hardware.light@2.0-service.bridge
        android.hardware.gatekeeper@1.0-service.bridge
        android.hardware.nfc@1.2-service.bridge
        android.hardware.thermal@2.0-service.bridge
        android.hardware.sensors@2.1-service.bridge
        android.hardware.audio@6.0-service.bridge
        android.hardware.wifi@1.4-service.bridge
        android.hardware.wifi.supplicant@1.3-service.bridge
        gw_bezel_daemon
    )
    if [ "$ENABLE_RADIO" -eq 1 ]; then
        QEMU_BINS+=(android.hardware.radio@1.4-service.bridge)
    fi
    for exe in "${QEMU_BINS[@]}"; do
        PRELOAD_ARGS=()
        if [ "$exe" = "android.hardware.graphics.allocator@4.0-service.bridge" ] || \
           [ "$exe" = "android.hardware.sensors@2.1-service.bridge" ]; then
            PRELOAD_ARGS=(LD_PRELOAD=/system/lib/libqemu_mock_procstate.so)
        elif [ "$exe" = "dccservice_stub" ]; then
            PRELOAD_ARGS=(LD_PRELOAD=/system/lib/libqemu_mock_dcc_ps.so)
        fi
        unshare -Urpf env LD_LIBRARY_PATH=/system/lib "${PRELOAD_ARGS[@]}" \
            qemu-arm-static -L "$QROOT" "$BIN_OUT/$exe" --self-test
    done
    echo "=== ALL 14/14 BRIDGE/DAEMON BINARIES PASSED ARM32 QEMU SELF-TEST ==="

    echo "=== [4b/5] Verifying libbacktrace.so bootconfig shim + libbacktrac0.so forwarding in QEMU ==="
    mkdir -p "$QROOT/proc"
    cat > "$QROOT/proc/cmdline" <<'EOF'
console=ram bootconfig androidboot.existing=from_cmdline
EOF
    cat > "$QROOT/proc/bootconfig" <<'EOF'
androidboot.hardware = "s5e5535"
androidboot.existing = "from_bootconfig"
androidboot.vbmeta.device = "PARTUUID=52444E41-494F-2044-5642-4D4554410000"
androidboot.boot_devices = "10a60000.dwmmc0", "10a70000.dwmmc1"
androidboot.spaced = "hello world"
kernel.non_androidboot = "ignored"
EOF
    cat > "$WORK/qemu_bootconfig_test.cpp" <<'EOF'
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <string>

namespace android {
namespace base {
bool ReadFileToString(const std::string& path, std::string* content, bool follow_symlinks = false);
}
}
class BacktraceMap;
class Backtrace {
public:
    static Backtrace* Create(int pid, int tid, BacktraceMap* map = nullptr);
};

int main() {
    std::string cmdline;
    if (!android::base::ReadFileToString("/proc/cmdline", &cmdline, true)) {
        fprintf(stderr, "FAIL: ReadFileToString(/proc/cmdline) returned false\n");
        return 1;
    }
    auto has = [&](const char* needle) { return cmdline.find(needle) != std::string::npos; };
    if (!has("androidboot.hardware=s5e5535") ||
        !has("androidboot.existing=from_cmdline") ||
        has("androidboot.existing=from_bootconfig") ||
        !has("androidboot.vbmeta.device=PARTUUID=52444E41-494F-2044-5642-4D4554410000") ||
        !has("androidboot.boot_devices=10a60000.dwmmc0,10a70000.dwmmc1") ||
        !has("androidboot.spaced=\"hello world\"") ||
        has("kernel.non_androidboot")) {
        fprintf(stderr, "FAIL: unexpected merged cmdline: [%s]\n", cmdline.c_str());
        return 2;
    }
    std::string raw_bc;
    if (!android::base::ReadFileToString("/proc/bootconfig", &raw_bc, true) || raw_bc.empty()) {
        fprintf(stderr, "FAIL: non-cmdline ReadFileToString broken\n");
        return 3;
    }
    // Verify original libbacktrace.so symbols resolve transparently via libbacktrac0.so -> libbacktrace.so
    void* bt_sym = dlsym(RTLD_DEFAULT, "_ZN9Backtrace6CreateEiiP12BacktraceMap");
    void* btm_sym = dlsym(RTLD_DEFAULT, "_ZN12BacktraceMap6CreateEib");
    if (!bt_sym || !btm_sym) {
        fprintf(stderr, "FAIL: Backtrace/BacktraceMap symbols missing (bt=%p btm=%p)\n", bt_sym, btm_sym);
        return 4;
    }
    printf("PASS: libbacktrac0 bootconfig shim merged cmdline (%zu B) + Backtrace::Create=%p BacktraceMap::Create=%p\n",
           cmdline.size(), bt_sym, btm_sym);
    return 0;
}
EOF
    "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$WORK/qemu_bootconfig_test.cpp" -o "$OBJ/qemu_bootconfig_test.o"
    # Link libbacktrac0.so BEFORE libbase.so (matching patched /system/bin/init DT_NEEDED order!)
    link_exe "$OBJ/qemu_bootconfig_test.o" "$WORK/qemu_bootconfig_test" \
        -Wl,--no-as-needed -l:libbacktrac0.so -lbase -Wl,--as-needed
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$WORK/qemu_bootconfig_test"
    rm -rf "$QROOT/proc"

    echo "=== [4c/5] Verifying libbluetooth.so ABI shim + AOSP 11 libbluetoot0.so in QEMU ==="
    cat > "$WORK/qemu_bt_shim_test.c" <<'EOF'
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int (*bt_init_fn)(void*, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
typedef const void* (*get_profile_fn)(const char*);
typedef int (*uart_test_fn)(int, int, int, int);
typedef int (*i2s_test_fn)(int);
typedef int (*hf_filter_fn)(const void*);

static void dummy_cb(void) {}

int main(void) {
    void* h = dlopen("libbluetooth.so", RTLD_NOW);
    if (!h) {
        fprintf(stderr, "FAIL: dlopen(libbluetooth.so) failed: %s\n", dlerror());
        return 1;
    }
    const uint32_t* iface = (const uint32_t*)dlsym(h, "bluetoothInterface");
    if (!iface) {
        fprintf(stderr, "FAIL: dlsym(bluetoothInterface) failed: %s\n", dlerror());
        return 2;
    }
    if (iface[0] != 152u) {
        fprintf(stderr, "FAIL: bluetoothInterface.size=%u (expected 152)\n", iface[0]);
        return 3;
    }
    for (unsigned i = 1; i < 38u; ++i) {
        if (iface[i] == 0u) {
            fprintf(stderr, "FAIL: bluetoothInterface[%u] is NULL\n", i);
            return 4;
        }
    }
    uart_test_fn ufn = (uart_test_fn)(uintptr_t)iface[36];
    i2s_test_fn ifn = (i2s_test_fn)(uintptr_t)iface[37];
    if (ufn(1, 2, 3, 4) != 0 || ifn(1) != 0) {
        fprintf(stderr, "FAIL: OPPO loopback test stubs returned non-zero\n");
        return 5;
    }
    /* Pass a 68-byte OPPO bt_callbacks_t (17 words) to verify shim_init 68B->56B adaptation */
    uint32_t oppo_cb[17];
    oppo_cb[0] = sizeof(oppo_cb);
    for (unsigned i = 1; i < 17u; ++i) {
        oppo_cb[i] = (uint32_t)(uintptr_t)&dummy_cb;
    }
    bt_init_fn init_fn = (bt_init_fn)(uintptr_t)iface[1];
    int irc = init_fn(oppo_cb, 0, 0, 0, 0, 0);
    if (irc != 0) {
        fprintf(stderr, "FAIL: bluetoothInterface.init() returned %d\n", irc);
        return 9;
    }
    get_profile_fn gpi = (get_profile_fn)(uintptr_t)iface[22];
    const uint32_t* gatt = (const uint32_t*)gpi("gatt");
    if (!gatt || gatt[0] != 28u) {
        fprintf(stderr, "FAIL: gatt interface invalid (%p size=%u)\n",
                (const void*)gatt, gatt ? gatt[0] : 0u);
        return 6;
    }
    const uint32_t* hf_cli = (const uint32_t*)gpi("handsfree_client");
    if (!hf_cli || hf_cli[0] != 80u || hf_cli[19] == 0u) {
        fprintf(stderr, "FAIL: handsfree_client interface invalid (%p size=%u)\n",
                (const void*)hf_cli, hf_cli ? hf_cli[0] : 0u);
        return 7;
    }
    hf_filter_fn ffn = (hf_filter_fn)(uintptr_t)hf_cli[19];
    if (ffn(NULL) != 0) {
        fprintf(stderr, "FAIL: handsfree_client.set_filter stub returned non-zero\n");
        return 8;
    }
    printf("PASS: libbluetooth.so ABI shim loaded libbluetoot0.so (size=%u, 38/38 slots, init(68B->56B)=0, gatt=28B, hf_client=80B)\n",
           iface[0]);
    return 0;
}
EOF
    "$CLANG" "${C_BASE_FLAGS[@]}" -c "$WORK/qemu_bt_shim_test.c" -o "$OBJ/qemu_bt_shim_test.o"
    link_exe "$OBJ/qemu_bt_shim_test.o" "$WORK/qemu_bt_shim_test"
    unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
        qemu-arm-static -L "$QROOT" "$WORK/qemu_bt_shim_test"

    echo "=== [4d/5] Verifying libbluetooth.so BDNAME + MCU ping (20/21) + GATT 0x100->0x140 + 0000bb15 shadow bridge in QEMU ==="
    cat > "$WORK/mock_libbluetoot0.c" <<'EOF'
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int type; int len; void* val; } prop_t;
typedef struct {
    uint16_t id;
    uint8_t  uuid[16];
    uint8_t  _pad0[2];
    uint32_t type;
    uint16_t attribute_handle;
    uint16_t start_handle;
    uint16_t end_handle;
    uint8_t  properties;
    uint8_t  _pad1;
    uint16_t permissions;
    uint8_t  _pad2[2];
} db_elem_t;
typedef struct {
    db_elem_t* begin;
    db_elem_t* end;
    db_elem_t* end_cap;
} db_vec_t;
typedef struct {
    uint8_t  value[600];
    uint16_t handle;
    uint16_t offset;
    uint16_t len;
    uint8_t  auth_req;
    uint8_t  _pad;
} gatt_resp_t;

typedef struct {
    uint8_t* begin;
    uint8_t* end;
    uint8_t* end_cap;
} byte_vec_t;
typedef void (*adapter_state_cb_t)(int);
typedef void (*adapter_props_cb_t)(int, int, prop_t*);
typedef void (*gatts_conn_cb_t)(int, int, int, const void*);
typedef void (*gatts_svc_added_cb_t)(int, int, db_vec_t*);
typedef void (*gatts_svc_hdl_cb_t)(int, int, int);
typedef void (*gatts_req_write_cb_t)(int, int, const void*, int, int, int, int, void*);
typedef void (*gatts_ind_sent_cb_t)(int, int);

static adapter_state_cb_t g_state_cb = 0;
static adapter_props_cb_t g_cb = 0;
static const uint32_t* g_gatts_cb = 0;
static int g_ready = 0;
static int g_mode = 0; /* 0 = placeholder "hello", 1 = persisted custom "My Watch" */
static char g_persisted_name[64];
static uint16_t g_last_desc_perm = 0;
static uint16_t g_last_char_perm = 0;
static int g_bb15_added_ok = 0;
static int g_last_rsp_handle = 0;
static volatile int g_rsp_count = 0;
static volatile int g_disc_count = 0;
static int g_last_ind_handle = 0;
static int g_last_ind_confirm = -1;
static volatile int g_ind_count = 0;
static int g_last_ind_len = 0;
static uint8_t g_last_ind_bytes[64];
static int g_deleted_handles[4];
static int g_deleted_count = 0;

static uint16_t get_u16(const uint8_t u[16]) {
    return (uint16_t)(((uint16_t)u[2] << 8) | u[3]);
}

static int mock_init(void* cbs, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    uint32_t* w = (uint32_t*)cbs;
    if (!w || w[0] != 56u) return 1;
    g_state_cb = (adapter_state_cb_t)(uintptr_t)w[1];
    g_cb = (adapter_props_cb_t)(uintptr_t)w[2];
    g_ready = 0;
    if (g_mode == 1) {
        strcpy(g_persisted_name, "My Watch");
    } else {
        g_persisted_name[0] = '\0';
    }
    return 0;
}
static int mock_enable(void) {
    if (!g_cb || !g_state_cb) return 1;
    uint8_t mac[6] = { 0x24, 0x24, 0xB7, 0x33, 0xAB, 0xCD };
    char name_buf[32];
    strcpy(name_buf, g_mode == 1 ? "My Watch" : "hello");
    prop_t props[2] = {
        { 2, 6, mac },
        { 1, (int)strlen(name_buf), name_buf },
    };
    g_ready = 0;
    g_cb(0, 2, props);
    if (g_mode == 0 && g_persisted_name[0] != '\0') return 10;
    g_ready = 1;
    g_state_cb(1);
    return 0;
}
static int mock_get_prop(int type) {
    if (!g_ready || !g_cb) return 2;
    if (type == 2) {
        uint8_t mac[6] = { 0x24, 0x24, 0xB7, 0x33, 0xAB, 0xCD };
        prop_t p = { 2, 6, mac };
        g_cb(0, 1, &p);
        return 0;
    }
    return 1; /* AOSP rejects unknown custom props like 20/21 */
}
static int mock_set_prop(const prop_t* p) {
    if (!g_ready) return 2;
    if (!p || p->type != 1 || !p->val || p->len <= 0 || p->len >= (int)sizeof(g_persisted_name)) return 1;
    memcpy(g_persisted_name, p->val, (size_t)p->len);
    g_persisted_name[p->len] = '\0';
    return 0;
}
static uint32_t g_mock_client_cb = 0;
static uint32_t g_mock_scanner_cb = 0;
static int mock_gatt_init(const void* cbs) {
    const uint32_t* w = (const uint32_t*)cbs;
    if (!w || w[0] != 16u || !w[1] || !w[2] || !w[3]) return 1;
    g_mock_client_cb = w[1];
    g_gatts_cb = (const uint32_t*)(uintptr_t)w[2];
    g_mock_scanner_cb = w[3];
    return 0;
}
static void mock_gatt_cleanup(void) { g_gatts_cb = 0; g_mock_client_cb = 0; g_mock_scanner_cb = 0; }
static int mock_gatts_disconnect(int server_if, const void* bda, int conn_id) {
    (void)server_if; (void)bda; (void)conn_id;
    g_disc_count++;
    return 0;
}
static int mock_gatts_add_service(int server_if, db_vec_t* vec) {
    if (!vec || !vec->begin || vec->end < vec->begin) return 1;
    size_t n = (size_t)(vec->end - vec->begin);
    uint16_t svc = n > 0 ? get_u16(vec->begin[0].uuid) : 0u;
    for (size_t i = 0; i < n; ++i) {
        db_elem_t* el = &vec->begin[i];
        if (svc == 0xafafu) {
            if (el->type == 3u) g_last_char_perm = el->permissions;
            if (el->type == 4u) g_last_desc_perm = el->permissions;
        }
    }
    if (svc == 0xaa15u && n == 5u && g_gatts_cb && g_gatts_cb[2]) {
        db_elem_t assigned[5];
        memcpy(assigned, vec->begin, sizeof(assigned));
        for (size_t i = 0; i < 5u; ++i) {
            assigned[i].attribute_handle = (uint16_t)(50u + i);
            assigned[i].start_handle = 50u;
            assigned[i].end_handle = 54u;
        }
        db_vec_t cbv = { assigned, assigned + 5, assigned + 5 };
        ((gatts_svc_added_cb_t)(uintptr_t)g_gatts_cb[2])(0, server_if, &cbv);
    } else if (svc == 0xbb15u && n == 5u && g_gatts_cb && g_gatts_cb[2]) {
        db_elem_t* src = vec->begin;
        /* Verify exact BES2700 MCU table: bb15, bb16(0x50/0x03f7), 2902(0x48/0x03f7), bb18(0x08/0x0010), bb17(0x04/0x0010) */
        if (src[0].type == 0u && get_u16(src[0].uuid) == 0xbb15u &&
            src[1].type == 3u && get_u16(src[1].uuid) == 0xbb16u && src[1].properties == 0x50u && src[1].permissions == 0x03f7u &&
            src[2].type == 4u && get_u16(src[2].uuid) == 0x2902u && src[2].properties == 0x48u && src[2].permissions == 0x03f7u &&
            src[3].type == 4u && get_u16(src[3].uuid) == 0xbb18u && src[3].properties == 0x08u && src[3].permissions == 0x0010u &&
            src[4].type == 3u && get_u16(src[4].uuid) == 0xbb17u && src[4].properties == 0x04u && src[4].permissions == 0x0010u) {
            g_bb15_added_ok = 1;
        }
        db_elem_t assigned[5];
        memcpy(assigned, src, sizeof(assigned));
        /* Simulate std::vector move + free like AOSP 11 btif_gatts_add_service */
        free(src);
        vec->begin = vec->end = vec->end_cap = 0;
        for (size_t i = 0; i < 5u; ++i) {
            assigned[i].attribute_handle = (uint16_t)(60u + i);
            assigned[i].start_handle = 60u;
            assigned[i].end_handle = 64u;
        }
        db_vec_t cbv = { assigned, assigned + 5, assigned + 5 };
        ((gatts_svc_added_cb_t)(uintptr_t)g_gatts_cb[2])(0, server_if, &cbv);
    }
    return 0;
}
static int mock_gatts_delete_service(int server_if, int srvc_hdl) {
    if (g_deleted_count < 4) g_deleted_handles[g_deleted_count++] = srvc_hdl;
    if (g_gatts_cb && g_gatts_cb[4]) {
        ((gatts_svc_hdl_cb_t)(uintptr_t)g_gatts_cb[4])(0, server_if, srvc_hdl);
    }
    return 0;
}
static int mock_gatts_send_indication(int server_if, int attr_hdl, int conn_id, int confirm, void* val) {
    (void)server_if;
    g_last_ind_handle = attr_hdl;
    g_last_ind_confirm = confirm;
    g_last_ind_len = 0;
    if (val) {
        byte_vec_t* bv = (byte_vec_t*)val;
        if (bv->begin && bv->end > bv->begin) {
            size_t n = (size_t)(bv->end - bv->begin);
            if (n > sizeof(g_last_ind_bytes)) n = sizeof(g_last_ind_bytes);
            memcpy(g_last_ind_bytes, bv->begin, n);
            g_last_ind_len = (int)n;
            /* Simulate AOSP 11 std::vector move+free on heap-allocated synthetic DM_WORK_MODE replies */
            if (n == 16u && bv->begin[7] == 0x23u) {
                free(bv->begin);
                bv->begin = bv->end = bv->end_cap = 0;
            }
        }
    }
    g_ind_count++;
    if (g_gatts_cb && g_gatts_cb[11]) {
        ((gatts_ind_sent_cb_t)(uintptr_t)g_gatts_cb[11])(conn_id, 0);
    }
    return 0;
}
static int mock_gatts_send_response(int conn_id, int trans_id, int status, const gatt_resp_t* resp) {
    (void)conn_id; (void)trans_id; (void)status;
    g_last_rsp_handle = resp ? (int)resp->handle : -1;
    g_rsp_count++;
    return 0;
}
static int mock_noop(void) { return 0; }

static uint32_t g_mock_gatt_server[11];
static uint32_t g_mock_gatt_iface[7];
static const void* mock_get_profile(const char* id) {
    if (id && strcmp(id, "gatt") == 0) return g_mock_gatt_iface;
    return 0;
}

__attribute__((visibility("default")))
const char* mock_get_persisted_name(void) { return g_persisted_name; }
__attribute__((visibility("default")))
void mock_set_mode(int mode) { g_mode = mode; }
__attribute__((visibility("default")))
uint16_t mock_get_last_desc_perm(void) { return g_last_desc_perm; }
__attribute__((visibility("default")))
uint16_t mock_get_last_char_perm(void) { return g_last_char_perm; }
__attribute__((visibility("default")))
int mock_get_bb15_added_ok(void) { return g_bb15_added_ok; }
__attribute__((visibility("default")))
int mock_get_last_rsp_handle(void) { return g_last_rsp_handle; }
__attribute__((visibility("default")))
int mock_get_rsp_count(void) { return g_rsp_count; }
__attribute__((visibility("default")))
int mock_get_disc_count(void) { return g_disc_count; }
__attribute__((visibility("default")))
int mock_get_last_ind_handle(void) { return g_last_ind_handle; }
__attribute__((visibility("default")))
int mock_get_last_ind_confirm(void) { return g_last_ind_confirm; }
__attribute__((visibility("default")))
int mock_get_ind_count(void) { return g_ind_count; }
__attribute__((visibility("default")))
int mock_get_last_ind_len(void) { return g_last_ind_len; }
__attribute__((visibility("default")))
int mock_get_last_ind_byte(int i) { return (i >= 0 && i < g_last_ind_len) ? (int)g_last_ind_bytes[i] : -1; }
__attribute__((visibility("default")))
int mock_get_deleted_count(void) { return g_deleted_count; }
__attribute__((visibility("default")))
int mock_get_deleted_handle(int i) { return (i >= 0 && i < g_deleted_count) ? g_deleted_handles[i] : 0; }
__attribute__((visibility("default")))
uint32_t mock_get_client_cb(void) { return g_mock_client_cb; }
__attribute__((visibility("default")))
uint32_t mock_get_scanner_cb(void) { return g_mock_scanner_cb; }
__attribute__((visibility("default")))
void mock_sim_conn(int conn_id, int server_if, int connected, const uint8_t bda[6]) {
    if (g_gatts_cb && g_gatts_cb[1]) {
        ((gatts_conn_cb_t)(uintptr_t)g_gatts_cb[1])(conn_id, server_if, connected, bda);
    }
}
__attribute__((visibility("default")))
void mock_sim_write_desc(int conn_id, int trans_id, const uint8_t bda[6], int hdl, int need_rsp) {
    if (g_gatts_cb && g_gatts_cb[8]) {
        ((gatts_req_write_cb_t)(uintptr_t)g_gatts_cb[8])(conn_id, trans_id, bda, hdl, 0, need_rsp, 0, 0);
    }
}
__attribute__((visibility("default")))
void mock_sim_write_desc_val(int conn_id, int trans_id, const uint8_t bda[6], int hdl, int need_rsp,
                             uint8_t* data, size_t len) {
    if (g_gatts_cb && g_gatts_cb[8]) {
        byte_vec_t bv = { data, data + len, data + len };
        ((gatts_req_write_cb_t)(uintptr_t)g_gatts_cb[8])(conn_id, trans_id, bda, hdl, 0, need_rsp, 0, &bv);
    }
}
__attribute__((visibility("default")))
void mock_sim_write_char(int conn_id, int trans_id, const uint8_t bda[6], int hdl, int need_rsp) {
    if (g_gatts_cb && g_gatts_cb[7]) {
        ((gatts_req_write_cb_t)(uintptr_t)g_gatts_cb[7])(conn_id, trans_id, bda, hdl, 0, need_rsp, 0, 0);
    }
}
__attribute__((visibility("default")))
void mock_sim_write_char_val(int conn_id, int trans_id, const uint8_t bda[6], int hdl, int need_rsp,
                             uint8_t* data, size_t len) {
    if (g_gatts_cb && g_gatts_cb[7]) {
        byte_vec_t bv = { data, data + len, data + len };
        ((gatts_req_write_cb_t)(uintptr_t)g_gatts_cb[7])(conn_id, trans_id, bda, hdl, 0, need_rsp, 0, &bv);
    }
}

__attribute__((visibility("default")))
uint32_t bluetoothInterface[36];

__attribute__((constructor))
static void mock_ctor(void) {
    bluetoothInterface[0] = 144u;
    for (unsigned i = 1; i < 36u; ++i) bluetoothInterface[i] = (uint32_t)(uintptr_t)&mock_noop;
    bluetoothInterface[1] = (uint32_t)(uintptr_t)&mock_init;
    bluetoothInterface[2] = (uint32_t)(uintptr_t)&mock_enable;
    bluetoothInterface[6] = (uint32_t)(uintptr_t)&mock_get_prop;
    bluetoothInterface[7] = (uint32_t)(uintptr_t)&mock_set_prop;
    bluetoothInterface[22] = (uint32_t)(uintptr_t)&mock_get_profile;

    for (unsigned i = 0; i < 11u; ++i) g_mock_gatt_server[i] = (uint32_t)(uintptr_t)&mock_noop;
    g_mock_gatt_server[3] = (uint32_t)(uintptr_t)&mock_gatts_disconnect;
    g_mock_gatt_server[4] = (uint32_t)(uintptr_t)&mock_gatts_add_service;
    g_mock_gatt_server[6] = (uint32_t)(uintptr_t)&mock_gatts_delete_service;
    g_mock_gatt_server[7] = (uint32_t)(uintptr_t)&mock_gatts_send_indication;
    g_mock_gatt_server[8] = (uint32_t)(uintptr_t)&mock_gatts_send_response;
    g_mock_gatt_iface[0] = 28u;
    for (unsigned i = 1; i < 7u; ++i) g_mock_gatt_iface[i] = (uint32_t)(uintptr_t)&mock_noop;
    g_mock_gatt_iface[1] = (uint32_t)(uintptr_t)&mock_gatt_init;
    g_mock_gatt_iface[2] = (uint32_t)(uintptr_t)&mock_gatt_cleanup;
    g_mock_gatt_iface[4] = (uint32_t)(uintptr_t)&g_mock_gatt_server[0];
}
EOF
    "$CLANG" "${C_BASE_FLAGS[@]}" -fPIC -c "$WORK/mock_libbluetoot0.c" -o "$OBJ/mock_libbluetoot0.o"
    "$CLANG" --target=armv7a-linux-androideabi30 -march=armv7-a -mfloat-abi=softfp -mfpu=neon \
        -fuse-ld=lld -shared -nostdlib -Bsymbolic -Wl,-soname,libbluetoot0.so \
        "$CRT_SO_BEG" "$OBJ/mock_libbluetoot0.o" \
        -L"$SYSROOT/lib" -lc "$RT_BUILTINS" "$CRT_SO_END" \
        -o "$WORK/mock_libbluetoot0.so"
    cat > "$WORK/qemu_bt_bdname_test.c" <<'EOF'
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct { int type; int len; void* val; } prop_t;
typedef struct {
    uint16_t id;
    uint8_t  uuid[16];
    uint8_t  _pad0[2];
    uint32_t type;
    uint16_t attribute_handle;
    uint16_t start_handle;
    uint16_t end_handle;
    uint8_t  properties;
    uint8_t  _pad1;
    uint16_t permissions;
    uint8_t  _pad2[2];
} db_elem_t;
typedef struct {
    db_elem_t* begin;
    db_elem_t* end;
    db_elem_t* end_cap;
} db_vec_t;
typedef struct {
    uint8_t* begin;
    uint8_t* end;
    uint8_t* end_cap;
} byte_vec_t;
typedef struct {
    uint8_t  value[600];
    uint16_t handle;
    uint16_t offset;
    uint16_t len;
    uint8_t  auth_req;
    uint8_t  _pad;
} gatt_resp_t;

typedef int (*bt_init_fn)(void*, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
typedef int (*bt_enable_fn)(void);
typedef int (*bt_get_prop_fn)(int);
typedef const void* (*bt_get_profile_fn)(const char*);
typedef int (*gatt_init_fn)(const void*);
typedef int (*gatts_disconnect_fn)(int, const void*, int);
typedef int (*gatts_add_service_fn)(int, db_vec_t*);
typedef int (*gatts_delete_service_fn)(int, int);
typedef int (*gatts_send_ind_fn)(int, int, int, int, void*);
typedef int (*gatts_send_rsp_fn)(int, int, int, const gatt_resp_t*);
typedef const char* (*get_persisted_fn)(void);
typedef void (*set_mode_fn)(int);
typedef uint16_t (*get_perm_fn)(void);
typedef int (*get_int_fn)(void);
typedef int (*get_int_idx_fn)(int);
typedef void (*sim_conn_fn)(int, int, int, const uint8_t[6]);
typedef void (*sim_write_fn)(int, int, const uint8_t[6], int, int);
typedef void (*sim_write_val_fn)(int, int, const uint8_t[6], int, int, uint8_t*, size_t);

static char g_seen_name[64];
static int g_seen_state_on = 0;
static int g_seen_stack_ping_on = 0;
static char g_persisted_at_state_on[64];
static int g_java_svc_added_cnt = 0;
static int g_java_svc_deleted_cnt = 0;
static int g_java_last_del_hdl = 0;
static int g_java_last_write_desc_hdl = 0;
static int g_java_last_write_char_hdl = 0;
static volatile int g_java_ind_sent_cnt = 0;
static const uint32_t* g_gsrv_for_cb = 0;
static int g_handoff_test_active = 0;
static int g_java_handoff_unsub_seen = 0;
static int g_java_handoff_sub_seen = 0;
static int g_java_desc_write_cnt = 0;

static void fill_bt_uuid(uint8_t out[16], uint16_t u16) {
    static const uint8_t tail[12] = {0x00,0x00,0x10,0x00,0x80,0x00,0x00,0x80,0x5f,0x9b,0x34,0xfb};
    out[0] = 0; out[1] = 0; out[2] = (uint8_t)(u16 >> 8); out[3] = (uint8_t)(u16 & 0xff);
    memcpy(out + 4, tail, 12);
}

static void dummy_cb(void) {}
static void on_state_changed(int state) {
    if (state == 1) {
        g_seen_state_on = 1;
        void* mh = dlopen("libbluetoot0.so", RTLD_NOLOAD | RTLD_NOW);
        get_persisted_fn gp = mh ? (get_persisted_fn)dlsym(mh, "mock_get_persisted_name") : NULL;
        if (gp) {
            snprintf(g_persisted_at_state_on, sizeof(g_persisted_at_state_on), "%s", gp());
        }
    } else if (state == 5) {
        g_seen_stack_ping_on++;
    }
}
static void on_adapter_props(int status, int n, prop_t* props) {
    (void)status;
    for (int i = 0; i < n; ++i) {
        if (props[i].type == 1 && props[i].val && props[i].len > 0 && props[i].len < 63) {
            memcpy(g_seen_name, props[i].val, (size_t)props[i].len);
            g_seen_name[props[i].len] = '\0';
        }
    }
}
static void java_svc_added_cb(int status, int server_if, db_vec_t* svc) {
    (void)status; (void)server_if; (void)svc;
    g_java_svc_added_cnt++;
}
static void java_svc_deleted_cb(int status, int server_if, int hdl) {
    (void)status; (void)server_if;
    g_java_svc_deleted_cnt++;
    g_java_last_del_hdl = hdl;
}
static void java_write_char_cb(int cid, int tid, const void* bda, int hdl, int off, int nrsp, int prep, void* v) {
    (void)cid; (void)tid; (void)bda; (void)off; (void)nrsp; (void)prep; (void)v;
    g_java_last_write_char_hdl = hdl;
}
static void java_write_desc_cb(int cid, int tid, const void* bda, int hdl, int off, int nrsp, int prep, void* v) {
    (void)off; (void)nrsp; (void)prep;
    g_java_last_write_desc_hdl = hdl;
    g_java_desc_write_cnt++;
    if (g_handoff_test_active && g_gsrv_for_cb && v) {
        byte_vec_t* bv = (byte_vec_t*)v;
        if (bv->begin && bv->end >= bv->begin + 2) {
            gatt_resp_t rsp;
            memset(&rsp, 0, sizeof(rsp));
            rsp.handle = (uint16_t)hdl;
            ((gatts_send_rsp_fn)(uintptr_t)g_gsrv_for_cb[8])(cid, tid, 0, &rsp);
            if (bv->begin[0] == 0x00u && bv->begin[1] == 0x00u) {
                g_java_handoff_unsub_seen++;
                /* Simulate HeyAccessory BleServerConnection.close() -> serverDisconnect() */
                ((gatts_disconnect_fn)(uintptr_t)g_gsrv_for_cb[3])(5, bda, cid);
            } else if (bv->begin[0] == 0x01u && bv->begin[1] == 0x00u && g_java_handoff_unsub_seen == 1) {
                g_java_handoff_sub_seen++;
            }
        }
    }
}
static void java_ind_sent_cb(int conn_id, int status) {
    (void)conn_id; (void)status;
    g_java_ind_sent_cnt++;
}

int main(void) {
    void* h = dlopen("libbluetooth.so", RTLD_NOW);
    if (!h) { fprintf(stderr, "FAIL dlopen: %s\n", dlerror()); return 1; }
    const uint32_t* iface = (const uint32_t*)dlsym(h, "bluetoothInterface");
    uint32_t oppo_cb[17];
    oppo_cb[0] = sizeof(oppo_cb);
    for (unsigned i = 1; i < 17u; ++i) oppo_cb[i] = (uint32_t)(uintptr_t)&dummy_cb;
    oppo_cb[1] = (uint32_t)(uintptr_t)&on_state_changed;
    oppo_cb[2] = (uint32_t)(uintptr_t)&on_adapter_props;

    /* Case 1: placeholder "hello" -> retried after BT_STATUS_NOT_READY, persisted on BT_STATE_ON */
    if (((bt_init_fn)(uintptr_t)iface[1])(oppo_cb, 0, 0, 0, 0, 0) != 0) return 2;
    /* MCU ping while BT OFF must return BT_STATUS_NOT_READY (2) and NOT fire state=5 */
    bt_get_prop_fn get_prop = (bt_get_prop_fn)(uintptr_t)iface[6];
    if (get_prop(20) != 2 || g_seen_stack_ping_on != 0) {
        fprintf(stderr, "FAIL case1_off_ping: ping_on=%d\n", g_seen_stack_ping_on);
        return 20;
    }
    if (((bt_enable_fn)(uintptr_t)iface[2])() != 0) return 3;
    if (!g_seen_state_on || strcmp(g_seen_name, "OPPO Watch X2 ABCD") != 0 ||
        strcmp(g_persisted_at_state_on, "OPPO Watch X2 ABCD") != 0) {
        fprintf(stderr, "FAIL case1: state_on=%d seen='%s' persisted='%s'\n",
                g_seen_state_on, g_seen_name, g_persisted_at_state_on);
        return 4;
    }

    /* Case 2: OPPO MCU ping get_adapter_property(20) -> state=5, prop 21 -> 0 (no crash) */
    if (get_prop(20) != 0 || g_seen_stack_ping_on != 1) {
        fprintf(stderr, "FAIL case2 mcu_ping: ping_on=%d\n", g_seen_stack_ping_on);
        return 9;
    }
    if (get_prop(21) != 0) {
        fprintf(stderr, "FAIL case2 assert_prop_21\n");
        return 10;
    }

    /* Case 3: GATT server add_service normalizes 0x0100 descriptor -> 0x0140, preserves 0x0144 char */
    const uint32_t* gatt = (const uint32_t*)((bt_get_profile_fn)(uintptr_t)iface[22])("gatt");
    if (!gatt || gatt[0] != 28u || !gatt[1] || !gatt[4]) return 11;
    uint32_t java_gatts_cb[16];
    for (unsigned i = 0; i < 16u; ++i) java_gatts_cb[i] = (uint32_t)(uintptr_t)&dummy_cb;
    java_gatts_cb[2] = (uint32_t)(uintptr_t)&java_svc_added_cb;
    java_gatts_cb[4] = (uint32_t)(uintptr_t)&java_svc_deleted_cb;
    java_gatts_cb[7] = (uint32_t)(uintptr_t)&java_write_char_cb;
    java_gatts_cb[8] = (uint32_t)(uintptr_t)&java_write_desc_cb;
    java_gatts_cb[11] = (uint32_t)(uintptr_t)&java_ind_sent_cb;
    uint32_t dummy_cli_cb = 0x11111111u;
    uint32_t dummy_scn_cb = 0x33333333u;
    uint32_t gatt_cb[4] = {
        16u,
        (uint32_t)(uintptr_t)&dummy_cli_cb,
        (uint32_t)(uintptr_t)&java_gatts_cb[0],
        (uint32_t)(uintptr_t)&dummy_scn_cb,
    };
    if (((gatt_init_fn)(uintptr_t)gatt[1])(gatt_cb) != 0) return 21;

    const uint32_t* gsrv = (const uint32_t*)(uintptr_t)gatt[4];
    g_gsrv_for_cb = gsrv;
    db_elem_t elems[3];
    memset(elems, 0, sizeof(elems));
    elems[0].type = 0u; fill_bt_uuid(elems[0].uuid, 0xafafu);
    elems[1].type = 3u; elems[1].properties = 0x54; elems[1].permissions = 0x0144;
    elems[2].type = 4u; elems[2].permissions = 0x0100; /* 0000afaf CCCD */
    db_vec_t vec = { &elems[0], &elems[3], &elems[3] };
    if (((gatts_add_service_fn)(uintptr_t)gsrv[4])(4, &vec) != 0) return 12;
    void* mh = dlopen("libbluetoot0.so", RTLD_NOLOAD | RTLD_NOW);
    typedef uint32_t (*get_u32_fn)(void);
    get_u32_fn gcli = mh ? (get_u32_fn)dlsym(mh, "mock_get_client_cb") : NULL;
    get_u32_fn gscn = mh ? (get_u32_fn)dlsym(mh, "mock_get_scanner_cb") : NULL;
    if (!gcli || !gscn || gcli() != gatt_cb[1] || gscn() != gatt_cb[3]) {
        fprintf(stderr, "FAIL case3 gatt_cb_ptrs: cli=0x%08x scn=0x%08x\n",
                gcli ? gcli() : 0u, gscn ? gscn() : 0u);
        return 29;
    }
    get_perm_fn gdp = mh ? (get_perm_fn)dlsym(mh, "mock_get_last_desc_perm") : NULL;
    get_perm_fn gcp = mh ? (get_perm_fn)dlsym(mh, "mock_get_last_char_perm") : NULL;
    if (!gdp || !gcp || gdp() != 0x0140u || gcp() != 0x0144u) {
        fprintf(stderr, "FAIL case3 gatt_perm: desc=0x%04x char=0x%04x\n",
                gdp ? gdp() : 0u, gcp ? gcp() : 0u);
        return 13;
    }

    /* Case 3b: 0000aa15 registration (with HeyAccessory desc order [aa18, 2902]) spawns shadow 0000bb15
     * and bidirectionally remaps writes, send_response, send_indication, reconnect, and delete_service. */
    db_elem_t aa15[5];
    memset(aa15, 0, sizeof(aa15));
    aa15[0].type = 0u; fill_bt_uuid(aa15[0].uuid, 0xaa15u); /* hdl 50 */
    aa15[1].type = 3u; fill_bt_uuid(aa15[1].uuid, 0xaa16u); /* hdl 51 */
    aa15[2].type = 4u; fill_bt_uuid(aa15[2].uuid, 0xaa18u); /* hdl 52 (reversed order vs bb15!) */
    aa15[3].type = 4u; fill_bt_uuid(aa15[3].uuid, 0x2902u); /* hdl 53 */
    aa15[4].type = 3u; fill_bt_uuid(aa15[4].uuid, 0xaa17u); /* hdl 54 */
    db_vec_t aa_vec = { &aa15[0], &aa15[5], &aa15[5] };
    if (((gatts_add_service_fn)(uintptr_t)gsrv[4])(5, &aa_vec) != 0) return 22;

    get_int_fn g_bb_ok = (get_int_fn)dlsym(mh, "mock_get_bb15_added_ok");
    get_int_fn g_rsp_h = (get_int_fn)dlsym(mh, "mock_get_last_rsp_handle");
    get_int_fn g_rsp_cnt = (get_int_fn)dlsym(mh, "mock_get_rsp_count");
    get_int_fn g_disc_cnt = (get_int_fn)dlsym(mh, "mock_get_disc_count");
    get_int_fn g_ind_h = (get_int_fn)dlsym(mh, "mock_get_last_ind_handle");
    get_int_fn g_ind_cfm = (get_int_fn)dlsym(mh, "mock_get_last_ind_confirm");
    get_int_fn g_ind_cnt = (get_int_fn)dlsym(mh, "mock_get_ind_count");
    get_int_fn g_ind_len = (get_int_fn)dlsym(mh, "mock_get_last_ind_len");
    get_int_idx_fn g_ind_byte = (get_int_idx_fn)dlsym(mh, "mock_get_last_ind_byte");
    get_int_fn g_del_cnt = (get_int_fn)dlsym(mh, "mock_get_deleted_count");
    get_int_idx_fn g_del_h = (get_int_idx_fn)dlsym(mh, "mock_get_deleted_handle");
    sim_conn_fn s_conn = (sim_conn_fn)dlsym(mh, "mock_sim_conn");
    sim_write_fn s_wdesc = (sim_write_fn)dlsym(mh, "mock_sim_write_desc");
    sim_write_val_fn s_wdesc_val = (sim_write_val_fn)dlsym(mh, "mock_sim_write_desc_val");
    sim_write_fn s_wchar = (sim_write_fn)dlsym(mh, "mock_sim_write_char");
    sim_write_val_fn s_wchar_val = (sim_write_val_fn)dlsym(mh, "mock_sim_write_char_val");
    if (!g_bb_ok || !g_bb_ok() || g_java_svc_added_cnt != 1) {
        fprintf(stderr, "FAIL case3b bb15 spawn: ok=%d java_added=%d\n",
                g_bb_ok ? g_bb_ok() : 0, g_java_svc_added_cnt);
        return 23;
    }

    const uint8_t phone_bda[6] = { 0x65, 0x11, 0x22, 0x33, 0x28, 0xFC };
    s_conn(5, 5, 1, phone_bda);
    /* Write bb15 CCCD (hdl 62) -> Java must see aa15 CCCD (hdl 53, NOT 52!) */
    s_wdesc(5, 7, phone_bda, 62, 1);
    if (g_java_last_write_desc_hdl != 53) {
        fprintf(stderr, "FAIL case3b cccd remap: got %d expected 53\n", g_java_last_write_desc_hdl);
        return 24;
    }
    gatt_resp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.handle = 53;
    if (((gatts_send_rsp_fn)(uintptr_t)gsrv[8])(5, 7, 0, &rsp) != 0 || g_rsp_h() != 62) {
        fprintf(stderr, "FAIL case3b send_response remap: got %d expected 62\n", g_rsp_h());
        return 25;
    }
    /* Write bb17 char (hdl 64, no rsp) -> Java must see aa17 (hdl 54) */
    s_wchar(5, 8, phone_bda, 64, 0);
    if (g_java_last_write_char_hdl != 54) {
        fprintf(stderr, "FAIL case3b bb17 remap: got %d expected 54\n", g_java_last_write_char_hdl);
        return 26;
    }
    /* Java sends indication on aa16 (hdl 51) -> mock must receive bb16 (hdl 61) & forward ind_sent_cb */
    if (((gatts_send_ind_fn)(uintptr_t)gsrv[7])(5, 51, 5, 0, NULL) != 0 ||
        g_ind_h() != 61 || g_java_ind_sent_cnt != 1) {
        fprintf(stderr, "FAIL case3b indication remap: h=%d jind=%d\n", g_ind_h(), g_java_ind_sent_cnt);
        return 27;
    }

    /* Case 3c: Snoop real v116 wear:devicemanager SC rsp (sessionId=434=0x01B2) and inject
     * exact BES2700 MCU DM_WORK_MODE(35) reply with CRC-16/ARC while swallowing ind_sent_cb. */
    uint8_t sc_rsp_dm[37] = {
        0x00, 0x1F, 0xC8, 0x41,
        0x00, 0x04, 0x02, 0x6B, 0x28, 0xC7, 0x5C,
        'w','e','a','r',':','d','e','v','i','c','e','m','a','n','a','g','e','r',';',
        0x00, 0x00, 0x01, 0x01, 0xB2,
        0x24, 0xBF
    };
    byte_vec_t sc_vec = { sc_rsp_dm, sc_rsp_dm + sizeof(sc_rsp_dm), sc_rsp_dm + sizeof(sc_rsp_dm) };
    if (((gatts_send_ind_fn)(uintptr_t)gsrv[7])(5, 51, 5, 0, &sc_vec) != 0 || g_java_ind_sent_cnt != 2) {
        fprintf(stderr, "FAIL case3c sc_rsp ind: jind=%d\n", g_java_ind_sent_cnt);
        return 30;
    }
    int base_ind_cnt = g_ind_cnt();
    /* Exact v116 Attempt 1 request: 000A0780 06C80023100120022801 888F */
    uint8_t dm_req1[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x06, 0xC8, 0x00, 0x23,
        0x10, 0x01, 0x20, 0x02, 0x28, 0x01, 0x88, 0x8F
    };
    const uint8_t dm_exp1[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x06, 0xC8, 0x00, 0x23,
        0x08, 0x01, 0x10, 0x01, 0x18, 0x01, 0x50, 0x67
    };
    s_wchar_val(5, 9, phone_bda, 64, 0, dm_req1, sizeof(dm_req1));
    for (int w = 0; w < 100 && g_ind_cnt() < base_ind_cnt + 1; ++w) usleep(10000);
    if (g_ind_cnt() != base_ind_cnt + 1 || g_ind_h() != 61 || g_ind_cfm() != 0 ||
        g_ind_len() != 16 || g_java_ind_sent_cnt != 2) {
        fprintf(stderr, "FAIL case3c dm_reply1: cnt=%d h=%d cfm=%d len=%d jind=%d\n",
                g_ind_cnt(), g_ind_h(), g_ind_cfm(), g_ind_len(), g_java_ind_sent_cnt);
        return 31;
    }
    for (int i = 0; i < 16; ++i) {
        if (g_ind_byte(i) != (int)dm_exp1[i]) {
            fprintf(stderr, "FAIL case3c dm_reply1 byte[%d]=0x%02x expected 0x%02x\n",
                    i, g_ind_byte(i), dm_exp1[i]);
            return 32;
        }
    }
    /* Second request with req_f2=2 -> expects req_f2=2, resp_seq=2 (51D7) */
    uint8_t dm_req2[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x06, 0xC8, 0x00, 0x23,
        0x10, 0x02, 0x20, 0x02, 0x28, 0x01, 0x88, 0xCB
    };
    const uint8_t dm_exp2[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x06, 0xC8, 0x00, 0x23,
        0x08, 0x01, 0x10, 0x02, 0x18, 0x02, 0x51, 0xD7
    };
    s_wchar_val(5, 10, phone_bda, 64, 0, dm_req2, sizeof(dm_req2));
    for (int w = 0; w < 100 && g_ind_cnt() < base_ind_cnt + 2; ++w) usleep(10000);
    if (g_ind_cnt() != base_ind_cnt + 2 || g_ind_len() != 16 || g_java_ind_sent_cnt != 2) {
        fprintf(stderr, "FAIL case3c dm_reply2: cnt=%d len=%d jind=%d\n",
                g_ind_cnt(), g_ind_len(), g_java_ind_sent_cnt);
        return 33;
    }
    for (int i = 0; i < 16; ++i) {
        if (g_ind_byte(i) != (int)dm_exp2[i]) {
            fprintf(stderr, "FAIL case3c dm_reply2 byte[%d]=0x%02x expected 0x%02x\n",
                    i, g_ind_byte(i), dm_exp2[i]);
            return 34;
        }
    }
    /* Negative checks: cmd=36 on dm session and cmd=35 on wrong session 113 must NOT trigger */
    uint8_t neg_cmd36[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x06, 0xC8, 0x00, 0x24,
        0x10, 0x01, 0x20, 0x02, 0x28, 0x01, 0x48, 0xF9
    };
    uint8_t neg_sess[16] = {
        0x00, 0x0A, 0x07, 0x80, 0x01, 0xC4, 0x00, 0x23,
        0x10, 0x01, 0x20, 0x02, 0x28, 0x01, 0x52, 0x6B
    };
    s_wchar_val(5, 11, phone_bda, 64, 0, neg_cmd36, sizeof(neg_cmd36));
    s_wchar_val(5, 12, phone_bda, 64, 0, neg_sess, sizeof(neg_sess));
    usleep(380000);
    if (g_ind_cnt() != base_ind_cnt + 2) {
        fprintf(stderr, "FAIL case3c negative triggered unexpected ind: cnt=%d\n", g_ind_cnt());
        return 35;
    }

    /* Case 3d: Seamless 0000bb15 -> 0000aa15 handoff (v0.2.18).
     * iOS writes {0x01, 0x00} to real 0000aa15 CCCD (hdl 53) while conn 5 is on 0000bb15:
     *   1. Shim injects synthetic {0x00, 0x00} unsubscribe to Java and swallows its
     *      sendResponse() + serverDisconnect() (so BLE link stays up!).
     *   2. Shim then delivers real {0x01, 0x00} subscribe to Java on hdl 53.
     *   3. Subsequent send_indication(hdl 51) stays on real 0000aa16 (hdl 51, NOT 61!).
     *   4. Post-handoff 0000bb15 CCCD unsubscribe (hdl 62) is isolated locally (never hits Java). */
    g_handoff_test_active = 1;
    int pre_rsp_cnt = g_rsp_cnt();
    int pre_disc_cnt = g_disc_cnt();
    uint8_t sub_val[2] = { 0x01u, 0x00u };
    s_wdesc_val(5, 31, phone_bda, 53, 1, sub_val, 2);
    g_handoff_test_active = 0;
    if (g_java_handoff_unsub_seen != 1 || g_java_handoff_sub_seen != 1 ||
        g_disc_cnt() != pre_disc_cnt || g_rsp_cnt() != pre_rsp_cnt + 1 || g_rsp_h() != 53) {
        fprintf(stderr, "FAIL case3d handoff: unsub=%d sub=%d disc=%d/%d rsp=%d/%d h=%d\n",
                g_java_handoff_unsub_seen, g_java_handoff_sub_seen,
                g_disc_cnt(), pre_disc_cnt, g_rsp_cnt(), pre_rsp_cnt + 1, g_rsp_h());
        return 37;
    }
    /* Indication on aa16 (hdl 51) now targets real 0000aa16 (51), NOT bb16 (61), and forwards ind_sent_cb */
    if (((gatts_send_ind_fn)(uintptr_t)gsrv[7])(5, 51, 5, 0, NULL) != 0 ||
        g_ind_h() != 51 || g_java_ind_sent_cnt != 3) {
        fprintf(stderr, "FAIL case3d post-handoff aa16 ind: h=%d jind=%d\n", g_ind_h(), g_java_ind_sent_cnt);
        return 38;
    }
    /* Late 0000bb15 CCCD unsubscribe (hdl 62) must be answered locally (hdl 62) and NOT reach Java */
    int pre_jdesc = g_java_desc_write_cnt;
    uint8_t unsub_val[2] = { 0x00u, 0x00u };
    s_wdesc_val(5, 32, phone_bda, 62, 1, unsub_val, 2);
    if (g_java_desc_write_cnt != pre_jdesc || g_rsp_h() != 62) {
        fprintf(stderr, "FAIL case3d post-handoff bb15 isolation: jdesc=%d/%d rsph=%d\n",
                g_java_desc_write_cnt, pre_jdesc, g_rsp_h());
        return 39;
    }
    /* Re-establish bb15 on conn 5 after real aa15 unsubscribe to keep reconnect affinity test intact */
    s_wdesc_val(5, 33, phone_bda, 53, 1, unsub_val, 2);
    s_wdesc(5, 34, phone_bda, 62, 1);

    /* Disconnect conn 5, reconnect phone_bda on conn 9 -> BDA affinity remaps unsolicited ind 51->61,
     * and stale sessionId=434 from conn 5 must NOT trigger on conn 9. */
    s_conn(5, 5, 0, phone_bda);
    s_conn(9, 5, 1, phone_bda);
    if (((gatts_send_ind_fn)(uintptr_t)gsrv[7])(5, 51, 9, 0, NULL) != 0 ||
        g_ind_h() != 61 || g_java_ind_sent_cnt != 4) {
        fprintf(stderr, "FAIL case3b reconnect affinity: h=%d jind=%d\n", g_ind_h(), g_java_ind_sent_cnt);
        return 28;
    }
    int pre_stale_cnt = g_ind_cnt();
    s_wchar_val(9, 13, phone_bda, 64, 0, dm_req1, sizeof(dm_req1));
    usleep(350000);
    if (g_ind_cnt() != pre_stale_cnt) {
        fprintf(stderr, "FAIL case3c stale session fired after disconnect: cnt=%d\n", g_ind_cnt());
        return 36;
    }
    /* Delete aa15 (hdl 50) -> both 50 and shadow 60 deleted; Java only sees 50 */
    if (((gatts_delete_service_fn)(uintptr_t)gsrv[6])(5, 50) != 0 ||
        g_del_cnt() != 2 || g_del_h(0) != 50 || g_del_h(1) != 60 ||
        g_java_svc_deleted_cnt != 1 || g_java_last_del_hdl != 50) {
        fprintf(stderr, "FAIL case3b delete: cnt=%d h0=%d h1=%d jcnt=%d jh=%d\n",
                g_del_cnt(), g_del_h(0), g_del_h(1), g_java_svc_deleted_cnt, g_java_last_del_hdl);
        return 29;
    }

    /* Case 4: persisted user custom name "My Watch" survives BT restart / BT_STATE_ON */
    set_mode_fn sm = mh ? (set_mode_fn)dlsym(mh, "mock_set_mode") : NULL;
    if (!sm) return 5;
    sm(1);
    g_seen_state_on = 0;
    g_seen_name[0] = '\0';
    g_persisted_at_state_on[0] = '\0';
    if (((bt_init_fn)(uintptr_t)iface[1])(oppo_cb, 0, 0, 0, 0, 0) != 0) return 6;
    if (((bt_enable_fn)(uintptr_t)iface[2])() != 0) return 7;
    if (!g_seen_state_on || strcmp(g_seen_name, "My Watch") != 0 ||
        strcmp(g_persisted_at_state_on, "My Watch") != 0) {
        fprintf(stderr, "FAIL case4: state_on=%d seen='%s' persisted='%s'\n",
                g_seen_state_on, g_seen_name, g_persisted_at_state_on);
        return 8;
    }

    printf("PASS: libbluetooth.so BDNAME + MCU ping(OFF->2,ON->5,21->0) + GATT(0x100->0x140) + 0000bb15 shadow + DM_WORK_MODE(35) + bb15->aa15 handoff\n");
    return 0;
}
EOF
    "$CLANG" "${C_BASE_FLAGS[@]}" -c "$WORK/qemu_bt_bdname_test.c" -o "$OBJ/qemu_bt_bdname_test.o"
    link_exe "$OBJ/qemu_bt_bdname_test.o" "$WORK/qemu_bt_bdname_test"
    mkdir -p "$QROOT/tmp/bt_mock"
    cp "$WORK/mock_libbluetoot0.so" "$QROOT/tmp/bt_mock/libbluetoot0.so"
    unshare -Urpf env LD_LIBRARY_PATH=/tmp/bt_mock:/system/lib \
        qemu-arm-static -L "$QROOT" "$WORK/qemu_bt_bdname_test"
    rm -rf "$QROOT/tmp/bt_mock"

    if [ -n "$VENDOR_ROOT" ] && [ -d "$VENDOR_ROOT/lib" ]; then
        echo "=== [5/5] Running 7/7 SM-L705F Real Vendor .so Cross-Binary Wire Tests in QEMU ==="
        QVROOT="$WORK/qemu_vendor_root"
        rm -rf "$QVROOT"
        mkdir -p "$QVROOT/system/bin" "$QVROOT/system/lib" "$QVROOT/vendor/lib" "$QVROOT/linkerconfig" "$QVROOT/tmp"
        cp "$SYSROOT/bin/linker" "$QVROOT/system/bin/linker"
        cp "$SYSROOT/lib/"*.so "$QVROOT/system/lib/"
        cp "$LIB_OUT/"*.so "$QVROOT/system/lib/"
        cp "$QROOT/system/lib/libqemu_mock_procstate.so" "$QVROOT/system/lib/"

        for vlib in \
            libc++.so libbase.so libcutils.so libutils.so libhidlbase.so libz.so libxml2.so \
            android.hardware.common-V2-ndk.so \
            android.hardware.common.fmq-V1-ndk.so \
            android.hardware.light-V2-ndk.so \
            android.hardware.gatekeeper-V1-ndk.so \
            android.hardware.security.keymint-V1-ndk.so \
            android.hardware.security.keymint-V3-ndk.so \
            android.hardware.security.keymint-V4-ndk.so \
            android.hardware.security.rkp-V3-ndk.so \
            android.hardware.security.secureclock-V1-ndk.so \
            android.hardware.security.sharedsecret-V1-ndk.so \
            android.hardware.nfc-V1-ndk.so \
            android.hardware.sensors-V3-ndk.so \
            android.hardware.wifi.common-V2-ndk.so \
            android.hardware.wifi-V1-ndk.so \
            android.hardware.wifi-V3-ndk.so \
            android.hardware.wifi.hostapd-V3-ndk.so \
            android.hardware.wifi.supplicant-V4-ndk.so \
            android.hardware.audio@7.0.so \
            android.hardware.audio.common@7.0.so \
            android.hardware.audio.common@7.0-enums.so; do
            [ -f "$VENDOR_ROOT/lib/$vlib" ] && cp "$VENDOR_ROOT/lib/$vlib" "$QVROOT/vendor/lib/"
        done

        cat > "$QVROOT/linkerconfig/ld.config.txt" <<EOF
dir.system = ${QVROOT}/system/bin/

[system]
additional.namespaces = sphal
namespace.default.isolated = true
namespace.default.search.paths = /system/lib
namespace.default.permitted.paths = /system/lib:/vendor/lib
namespace.default.links = sphal
namespace.default.link.sphal.allow_all_shared_libs = true

namespace.sphal.isolated = true
namespace.sphal.visible = true
namespace.sphal.search.paths = /vendor/lib
namespace.sphal.permitted.paths = /vendor/lib
namespace.sphal.links = default
namespace.sphal.link.default.shared_libs = libc.so:libm.so:libdl.so:liblog.so:libbinder_ndk.so:libbinder.so
EOF

        "$CLANGPP" "${CXX_BASE_FLAGS[@]}" -c "$SCRIPT_DIR/hal_bridges/stage2_vendor_wire_test.cpp" -o "$OBJ/stage2_vendor_wire_test.o"
        link_exe "$OBJ/stage2_vendor_wire_test.o" "$QVROOT/system/bin/stage2_vendor_wire_test" \
            -lbinder_ndk -llog
        unshare -Urpf env LD_PRELOAD=/system/lib/libqemu_mock_procstate.so \
            qemu-arm-static -L "$QVROOT" "$QVROOT/system/bin/stage2_vendor_wire_test"
    fi
fi
