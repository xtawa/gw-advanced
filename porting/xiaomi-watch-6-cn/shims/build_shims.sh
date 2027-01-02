#!/usr/bin/env bash
# Build & QEMU-verify the 2 ARM32 shims for Xiaomi Watch 6 (lingxi, HyperOS 4.0)
# on SM-L705F (Galaxy Watch Ultra, Android 16 / 202504):
#   1. libbinder_ndk.so (+ SONAME-patched libbinder_nd0.so) — adds LIBBINDER_NDK36
#   2. libvintf_compat.so — normalizes SM-L705F VINTF 9.0 / sepolicy 202504 -> 8.0 / 202404
#
# Usage:
#   ./build_shims.sh <lingxi_system_lib_dir> <out_dir> [ndk_dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PATCH_SONAME="$(cd "${SCRIPT_DIR}/../../oppo-watch-x2-cn/shims" && pwd)/patch_soname.py"

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <lingxi_system_lib_dir> <out_dir> [ndk_dir]" >&2
  exit 2
fi

SYS_LIB="$1"
OUT_DIR="$2"
NDK_DIR="${3:-${ANDROID_NDK_HOME:-/opt/android-sdk/ndk/27.2.12479018}}"

CC="${NDK_DIR}/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi35-clang"
CXX="${NDK_DIR}/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi35-clang++"

for bin in "$CC" "$CXX"; do
  if [ ! -x "$bin" ]; then
    echo "[ERROR] NDK compiler not found: $bin" >&2
    exit 1
  fi
done

mkdir -p "$OUT_DIR"

echo "=== [1/3] Patching SONAME libbinder_ndk.so -> libbinder_nd0.so ==="
python3 "$PATCH_SONAME" \
  "${SYS_LIB}/libbinder_ndk.so" \
  "${OUT_DIR}/libbinder_nd0.so" \
  "libbinder_ndk.so" \
  "libbinder_nd0.so"

echo "=== [2/3] Generating & compiling libbinder_ndk.so (187 fwd + LIBBINDER_NDK36) ==="
python3 "${SCRIPT_DIR}/gen_libbinder_ndk_shim.py" \
  --src-so "${SYS_LIB}/libbinder_ndk.so" \
  --out-c "${OUT_DIR}/libbinder_ndk_shim.gen.c" \
  --out-map "${OUT_DIR}/libbinder_ndk_shim.gen.map"

# Link directly against libbinder_nd0.so as DT_NEEDED too so Bionic always loads
# libbinder_nd0.so inside the system namespace even when libbinder_ndk.so is entered from sphal/vendor!
"$CC" -shared -fPIC -O2 -Wall -Wextra -Werror \
  -Wl,-soname,libbinder_ndk.so \
  -Wl,--version-script="${OUT_DIR}/libbinder_ndk_shim.gen.map" \
  -Wl,--no-undefined \
  -L"${OUT_DIR}" \
  "${OUT_DIR}/libbinder_ndk_shim.gen.c" \
  -ldl -l:libbinder_nd0.so \
  -o "${OUT_DIR}/libbinder_ndk.so"

echo "=== [3/4] Compiling libvintfxml.so (VINTF 9.0/202504/SDK36 -> 8.0/202404/SDK35) ==="
# Note: static-libstdc++ avoids any libc++.so ABI mismatch between NDK r27c (std::__ndk1)
# and lingxi's system libc++.so (std::__1); linking -ltinyxml2 keeps transitive symbol
# resolution intact when libvintf.so swaps DT_NEEDED libtinyxml2.so -> libvintfxml.so.
"$CXX" -shared -fPIC -O2 -std=c++17 -Wall -Wextra -Werror \
  -static-libstdc++ \
  -Wl,-soname,libvintfxml.so \
  -Wl,--exclude-libs,ALL \
  "${SCRIPT_DIR}/libvintf_compat.cpp" \
  -L"${SYS_LIB}" -ltinyxml2 -ldl \
  -o "${OUT_DIR}/libvintfxml.so"

echo "=== [4/4] Patching libvintf.so DT_NEEDED libtinyxml2.so -> libvintfxml.so ==="
python3 "$PATCH_SONAME" \
  "${SYS_LIB}/libvintf.so" \
  "${OUT_DIR}/libvintf.so" \
  "libtinyxml2.so" \
  "libvintfxml.so"

echo "=== Built ARM32 Shims Summary ==="
ls -lh "${OUT_DIR}/libbinder_ndk.so" "${OUT_DIR}/libbinder_nd0.so" "${OUT_DIR}/libvintfxml.so" "${OUT_DIR}/libvintf.so"
readelf -d "${OUT_DIR}/libbinder_ndk.so" | grep -E "SONAME|NEEDED"
readelf -d "${OUT_DIR}/libvintfxml.so" | grep -E "SONAME|NEEDED"
readelf -d "${OUT_DIR}/libvintf.so" | grep -E "SONAME|NEEDED"
readelf -W --dyn-syms "${OUT_DIR}/libbinder_ndk.so" | grep -E "LIBBINDER_NDK36|sched_setattr|sched_getattr"
