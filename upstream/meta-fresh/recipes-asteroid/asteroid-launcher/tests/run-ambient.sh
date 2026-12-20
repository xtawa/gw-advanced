#!/bin/sh
# run-ambient.sh <asteroid-launcher> <asteroid-gw4-aod-offload>: runs tst_ambient.cpp with the
# launcher's sources at the SRCREV of the recipe. Needs a C and a C++ compiler, patch and Qt 6
# with moc and QtTest. CXXFLAGS: for sanitizers.
# FUZZ_SECONDS: also fuzzes for so long, with clang; FUZZ_CORPUS: from these inputs, too.
# No single allocation may be larger than 32 MB then. The directory it works in stays.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$1" && pwd)
offload=$(cd "$2" && pwd)
tmp=$(mktemp -d)
echo "in $tmp"

cp -r "$launcher" "$tmp/launcher"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/launcher" < "$p"
done
cd "$tmp"
src=$tmp/launcher/lipstick/src/compositor
cp "$src"/ambientpicture.* "$src"/ambientoffload.* "$src"/ambientchange.h "$here"/ambient/* "$here/tst_ambient.cpp" .
moc=$(qmake6 -query QT_INSTALL_LIBEXECS)/moc
headers=$(qmake6 -query QT_INSTALL_HEADERS)
flags="-std=c++17 -g -O1 -fPIC -Wall -Wextra ${CXXFLAGS:-} -I. -I$offload/src -I$headers"
for m in QtCore QtGui QtTest; do flags="$flags -I$headers/$m"; done
libs="-lQt6Core -lQt6Gui -lQt6Test"
$moc ambientoffload.h -o moc_ambientoffload.cpp
$moc MDConfItem -o moc_mdconfitem.cpp -f"MDConfItem"
$moc tst_ambient.cpp -o tst_ambient.moc
# shellcheck disable=SC2086
c++ $flags -c layout.cpp -o layout.o
mkdir new old
cc -shared -fPIC -Wall -I"$offload/src" -o new/libaodoffload.so.0 fake-offload.c
cc -shared -fPIC -Wall -I"$offload/src" -DOLD -o old/libaodoffload.so.0 fake-offload.c
# shellcheck disable=SC2086
c++ $flags tst_ambient.cpp ambientoffload.cpp ambientpicture.cpp moc_ambientoffload.cpp moc_mdconfitem.cpp -o test $libs -ldl
export QT_QPA_PLATFORM=offscreen QT_FORCE_STDERR_LOGGING=1
LD_LIBRARY_PATH=$tmp/new ./test
LD_LIBRARY_PATH=$tmp/old ./test oldLibrary

[ -n "${FUZZ_SECONDS:-}" ] || exit 0
wrap="-Wl,--wrap=ioctl -Wl,--wrap=open -Wl,--wrap=mmap -Wl,--wrap=lpd_check"
mkdir objects corpus state
for f in "$offload"/src/face.c "$offload"/src/picture.c "$offload"/src/check.c "$offload"/src/offload.c model.c; do
    clang -g -O1 -std=gnu11 -fsanitize=address,undefined,fuzzer-no-link -I"$offload" -I"$offload/src" -c "$f" \
        -o "objects/$(basename "$f" .c).o"
done
# shellcheck disable=SC2086
clang++ $flags -fsanitize=address,undefined,fuzzer -fno-sanitize=vptr fuzz_ambient.cpp ambientpicture.cpp objects/*.o $wrap \
    -o fuzz -lQt6Core -lQt6Gui
SEEDS=$tmp/corpus LD_LIBRARY_PATH=$tmp/new ./test seeds
AOD_OFFLOAD_STATE=$tmp/state ASAN_OPTIONS=detect_leaks=0 ./fuzz -max_len=20000 -max_total_time="$FUZZ_SECONDS" \
    -malloc_limit_mb=32 -rss_limit_mb=2000 corpus ${FUZZ_CORPUS:+"$FUZZ_CORPUS"}
