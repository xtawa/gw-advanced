#!/bin/bash
# Builds layout.cpp (it compiles only if gnss-types.h is right) and mock-hal.
#   NDK      .../toolchains/llvm/prebuilt/linux-x86_64 of an Android NDK
#   CLANG    AOSP's prebuilt clang, for its libc++ headers (clang-r450784e)
#   AOSP     directory with checkouts of platform/system/{libhidl,libhwbinder,
#            core,libbase,logging,libfmq}
#   HIDL     what hidl-gen -L c++ makes of android.hardware.gnss@1.0 to @2.1,
#            gnss.measurement_corrections, gnss.visibility_control, and
#            -L c++-headers of android.hidl.base and manager
#   VENDOR   libraries of the watch: android.hardware.gnss@*.so, libhidlbase.so,
#            libutils.so, libcutils.so, liblog.so, libc++.so
#   OUT      where to
set -e
: "${NDK:?}" "${CLANG:?}" "${AOSP:?}" "${HIDL:?}" "${VENDOR:?}" "${OUT:?}"
HERE=$(dirname "$(readlink -f "$0")")
# the platform's libc++ namespace instead of the NDK's; the platform has no RTTI
FLAGS="--target=armv7a-linux-androideabi34 --sysroot=$NDK/sysroot -nostdinc++ -isystem $CLANG/include/c++/v1
    -std=c++17 -fno-rtti -O1 -fPIE -D_LIBCPP_ABI_NAMESPACE=__1 -w -I$HIDL"
for d in libhidl/base libhidl/transport libhwbinder core/libutils core/libcutils core/libsystem libbase logging/liblog; do
    FLAGS="$FLAGS -I$AOSP/$d/include"
done
"$CLANG/bin/clang++" $FLAGS -I"$AOSP/libfmq/base" -c "$HERE/layout.cpp" -o "$OUT/layout.o"
"$CLANG/bin/clang++" $FLAGS -I"$AOSP/libfmq/base" "$HERE/mock-hal.cpp" -o "$OUT/mock-hal" -fuse-ld=lld -nostdlib++ \
    -rtlib=compiler-rt -resource-dir "$(ls -d "$NDK"/lib/clang/*)" -L"$VENDOR" -Wl,--allow-shlib-undefined -pie \
    -l:android.hardware.gnss@1.0.so -l:android.hardware.gnss@1.1.so -l:android.hardware.gnss@2.0.so \
    -l:android.hardware.gnss@2.1.so -lhidlbase -lutils -lcutils -l:libc++.so -llog
