#!/usr/bin/env bash
# Shared ARM32 (armeabi-v7a / Android 11 API 30) compiler for
# android.hardware.radio@1.4-service.bridge.
#
# Supports two reproducible modes:
#   1. --vndk-dir <dir> --ndk-cxx <armv7a-linux-androideabi30-clang++>
#      Uses pinned AOSP prebuilts/vndk/v30 headers (std::__1 libc++ + HIDL radio@1.0..1.4
#      + radio.config@1.0..1.2 + libhidl/libhwbinder/libbinder_ndk) and extracted
#      target system/lib/*.so. Requires NO full AOSP checkout (used by GitHub Actions CI).
#   2. --aosp-src <dir> --cxx <clang++> --gen-headers <dir>
#      Used by local build_bridges.sh against an existing AOSP tree.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
VNDK_DIR=""
AOSP_SRC=""
GEN_HEADERS=""
CXX_BIN=""
SYS_LIB_DIR=""
OUT_BIN=""
WORK_DIR=""

while [ $# -gt 0 ]; do
    case "$1" in
        --vndk-dir)    VNDK_DIR="$2"; shift 2 ;;
        --aosp-src)    AOSP_SRC="$2"; shift 2 ;;
        --gen-headers) GEN_HEADERS="$2"; shift 2 ;;
        --ndk-cxx|--cxx) CXX_BIN="$2"; shift 2 ;;
        --system-lib)  SYS_LIB_DIR="$2"; shift 2 ;;
        --out)         OUT_BIN="$2"; shift 2 ;;
        --work-dir)    WORK_DIR="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$CXX_BIN" ] || [ -z "$SYS_LIB_DIR" ] || [ -z "$OUT_BIN" ]; then
    echo "Usage: $0 --ndk-cxx <clang++> --system-lib <dir> --out <bin> (--vndk-dir <dir> | --aosp-src <dir> --gen-headers <dir>)" >&2
    exit 2
fi

mkdir -p "$(dirname "$OUT_BIN")"
if [ -z "$WORK_DIR" ]; then
    WORK_DIR="$(mktemp -d)"
    trap 'rm -rf "$WORK_DIR"' EXIT
fi
mkdir -p "$WORK_DIR/libs" "$WORK_DIR/obj"

# Stage target shared libraries from mounted/extracted system image (resolving APEX paths)
REQUIRED_LIBS=(
    libc++.so
    liblog.so
    libutils.so
    libcutils.so
    libbase.so
    libhidlbase.so
    libbinder_ndk.so
    android.hardware.radio@1.0.so
    android.hardware.radio@1.1.so
    android.hardware.radio@1.2.so
    android.hardware.radio@1.3.so
    android.hardware.radio@1.4.so
    android.hardware.radio.config@1.0.so
    android.hardware.radio.config@1.1.so
    android.hardware.radio.config@1.2.so
    android.hidl.safe_union@1.0.so
)
OPTIONAL_LIBS=(
    libhwbinder.so
    libbinder.so
    libvndksupport.so
    android.hidl.base@1.0.so
    android.hidl.manager@1.0.so
    android.hidl.manager@1.1.so
    android.hidl.manager@1.2.so
    libbinder_nd0.so
    libz.so
    libpcre2.so
    libbacktrace.so
    libunwindstack.so
    liblzma.so
    libdexfile_support.so
)

SYS_ROOT="$(dirname "$SYS_LIB_DIR")"
stage_lib() {
    local lib="$1"
    local required="$2"
    for cand in \
        "$SYS_LIB_DIR/$lib" \
        "$SYS_ROOT/apex/com.android.vndk.current/lib/$lib" \
        "$SYS_ROOT/apex/com.android.runtime/lib/bionic/$lib"; do
        if [ -f "$cand" ]; then
            cp -L "$cand" "$WORK_DIR/libs/$lib"
            return 0
        fi
    done
    if [ "$required" = "1" ]; then
        echo "[ERROR] Missing required target ARM32 library: $lib (searched under $SYS_LIB_DIR and $SYS_ROOT/apex)" >&2
        exit 1
    fi
    return 0
}

for lib in "${REQUIRED_LIBS[@]}"; do
    stage_lib "$lib" 1
done
for lib in "${OPTIONAL_LIBS[@]}"; do
    stage_lib "$lib" 0
done

CXX_FLAGS=(
    --target=armv7a-linux-androideabi30
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp
    -std=c++17 -fPIE -O2 -Wall -Wextra
    -Wno-inconsistent-missing-override -Wno-deprecated-copy -Wno-unused-parameter
    -fno-exceptions -fno-rtti
    -nostdinc++
    -I"$SCRIPT_DIR"
)

if [ -n "$VNDK_DIR" ]; then
    VINC="$VNDK_DIR/arm/include"
    CXX_FLAGS+=(
        # NDK r30 Bionic API 30 <ctype.h> already defines inline is*_l/toupper_l/tolower_l;
        # skip obsolete VNDK30 pre-API-21 __posix_l_fallback.h redefinitions.
        -D_LIBCPP_SUPPORT_XLOCALE_POSIX_L_FALLBACK_H
        -isystem "$VINC/external/libcxx/include"
        -isystem "$VINC/external/libcxxabi/include"
        -I"$VINC/generated-headers/hardware/interfaces/radio/1.0/android.hardware.radio@1.0_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/1.1/android.hardware.radio@1.1_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/1.2/android.hardware.radio@1.2_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/1.3/android.hardware.radio@1.3_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/1.4/android.hardware.radio@1.4_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/config/1.0/android.hardware.radio.config@1.0_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/config/1.1/android.hardware.radio.config@1.1_genc++_headers/gen"
        -I"$VINC/generated-headers/hardware/interfaces/radio/config/1.2/android.hardware.radio.config@1.2_genc++_headers/gen"
        -I"$VINC/generated-headers/system/libhidl/transport/base/1.0/android.hidl.base@1.0_genc++_headers/gen"
        -I"$VINC/generated-headers/system/libhidl/transport/manager/1.0/android.hidl.manager@1.0_genc++_headers/gen"
        -I"$VINC/generated-headers/system/libhidl/transport/manager/1.1/android.hidl.manager@1.1_genc++_headers/gen"
        -I"$VINC/generated-headers/system/libhidl/transport/manager/1.2/android.hidl.manager@1.2_genc++_headers/gen"
        -I"$VINC/generated-headers/system/libhidl/transport/safe_union/1.0/android.hidl.safe_union@1.0_genc++_headers/gen"
        -I"$VINC/system/libhidl/base/include"
        -I"$VINC/system/libhidl/transport/include"
        -I"$VINC/system/libhwbinder/include"
        -I"$VINC/system/core/libutils/include"
        -I"$VINC/system/core/libcutils/include"
        -I"$VINC/system/core/libsystem/include"
        -I"$VINC/system/core/liblog/include_vndk"
        -I"$VINC/system/core/include"
        -I"$VINC/system/core/base/include"
        -I"$VINC/frameworks/native/libs/binder/ndk/include_ndk"
        -I"$VINC/frameworks/native/libs/binder/ndk/include_platform"
    )
elif [ -n "$AOSP_SRC" ] && [ -n "$GEN_HEADERS" ]; then
    CXX_FLAGS+=(
        -isystem "$AOSP_SRC/external/libcxx/include"
        -I"$GEN_HEADERS"
        -I"$AOSP_SRC/system/libhidl/base/include"
        -I"$AOSP_SRC/system/libhidl/transport/include"
        -I"$AOSP_SRC/system/libhwbinder/include"
        -I"$AOSP_SRC/system/core/libutils/include"
        -I"$AOSP_SRC/system/core/libcutils/include"
        -I"$AOSP_SRC/system/core/include"
        -I"$AOSP_SRC/system/libbase/include"
        -I"$AOSP_SRC/system/logging/liblog/include"
        -I"$AOSP_SRC/frameworks/native/libs/binder/ndk/include_ndk"
        -I"$AOSP_SRC/frameworks/native/libs/binder/ndk/include_platform"
    )
else
    echo "[ERROR] Must specify either --vndk-dir or (--aosp-src and --gen-headers)" >&2
    exit 2
fi

echo "[INFO] Compiling radio14_bridge_service.cpp with $CXX_BIN"
"$CXX_BIN" "${CXX_FLAGS[@]}" \
    -c "$SCRIPT_DIR/radio14_bridge_service.cpp" \
    -o "$WORK_DIR/obj/radio14_bridge_service.o"

echo "[INFO] Linking ARM32 PIE $OUT_BIN against extracted Android 11 system libs"
"$CXX_BIN" \
    --target=armv7a-linux-androideabi30 \
    -fuse-ld=lld -pie -nostdlib++ \
    -Wl,--dynamic-linker=/system/bin/linker \
    -Wl,--hash-style=gnu -Wl,--as-needed -Wl,--no-undefined \
    -Wl,-z,relro -Wl,-z,now \
    "$WORK_DIR/obj/radio14_bridge_service.o" \
    -L"$WORK_DIR/libs" \
    -Wl,--rpath-link="$WORK_DIR/libs" \
    "$WORK_DIR/libs/android.hardware.radio@1.4.so" \
    "$WORK_DIR/libs/android.hardware.radio@1.3.so" \
    "$WORK_DIR/libs/android.hardware.radio@1.2.so" \
    "$WORK_DIR/libs/android.hardware.radio@1.1.so" \
    "$WORK_DIR/libs/android.hardware.radio@1.0.so" \
    "$WORK_DIR/libs/android.hardware.radio.config@1.2.so" \
    "$WORK_DIR/libs/android.hardware.radio.config@1.1.so" \
    "$WORK_DIR/libs/android.hardware.radio.config@1.0.so" \
    "$WORK_DIR/libs/libhidlbase.so" \
    "$WORK_DIR/libs/libbinder_ndk.so" \
    "$WORK_DIR/libs/libutils.so" \
    "$WORK_DIR/libs/libcutils.so" \
    "$WORK_DIR/libs/liblog.so" \
    "$WORK_DIR/libs/libc++.so" \
    -lc -ldl -lm \
    -o "$OUT_BIN"

echo "=== Verifying ARM32 ELF ABI & Dependencies ==="
ELF_HDR="$(readelf -h "$OUT_BIN")"
ELF_PHDR="$(readelf -l "$OUT_BIN")"
ELF_DYN="$(readelf -d "$OUT_BIN")"
ELF_SYMS="$(readelf -sW "$OUT_BIN")"

grep -E 'Class:|Machine:|Type:' <<< "$ELF_HDR"
grep 'Requesting program interpreter' <<< "$ELF_PHDR"
grep 'NEEDED' <<< "$ELF_DYN"

grep -q 'ELF32' <<< "$ELF_HDR"
grep -q 'ARM' <<< "$ELF_HDR"
grep -q '/system/bin/linker' <<< "$ELF_PHDR"

# Hard ABI gates: NEVER link NDK libc++_shared.so or std::__ndk1 symbols (here-strings prevent SIGPIPE under pipefail)
if grep -q 'libc++_shared\.so' <<< "$ELF_DYN"; then
    echo "[ERROR] Binary unexpectedly links libc++_shared.so!" >&2
    exit 1
fi
if grep -q '__ndk1' <<< "$ELF_SYMS"; then
    echo "[ERROR] Binary contains NDK std::__ndk1 symbols (must use Android 11 std::__1)!" >&2
    exit 1
fi
if ! grep -q 'registerAsService' <<< "$ELF_SYMS"; then
    echo "[ERROR] Missing HIDL registerAsService symbol!" >&2
    exit 1
fi

# Strict DT_NEEDED allowlist for Android 11 system runtime
BAD_NEEDED="$(sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' <<< "$ELF_DYN" | grep -Ev '^(android\.hardware\.radio(@1\.[0-4]|\.config@1\.[0-2])\.so|android\.hidl\.safe_union@1\.0\.so|libhidlbase\.so|libbinder_ndk\.so|libutils\.so|libcutils\.so|liblog\.so|libc\+\+\.so|libc\.so|libdl\.so|libm\.so)$' || true)"
if [ -n "$BAD_NEEDED" ]; then
    echo "[ERROR] Unexpected DT_NEEDED in radio bridge binary: $BAD_NEEDED" >&2
    exit 1
fi

sha256sum "$OUT_BIN"
echo "[PASS] ARM32 radio bridge binary verified cleanly!"
