#!/bin/sh
# run-language.sh <asteroid-launcher>: runs tst_language.cpp with the launcher's sources
# at the SRCREV of the recipe. Needs a C++ compiler, patch and Qt 6 with moc and QtTest.
# Reads /usr/share/supported-languages, which has to have pl.utf8 and en_GB.utf8.
# SMALL_DISK: an empty file system of some 64 kB, for the test of a full disk.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$1" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$launcher" "$tmp/launcher"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/launcher" < "$p"
done
cd "$tmp"
src=$tmp/launcher/lipstick/src
cp "$src"/localemanager.* "$src"/keptlanguage.* "$here/homeapplication.h" "$here/tst_language.cpp" .
moc=$(qmake6 -query QT_INSTALL_LIBEXECS)/moc
headers=$(qmake6 -query QT_INSTALL_HEADERS)
flags="-std=c++20 -fPIC -Wall -Wextra ${CXXFLAGS:-} -I. -I$headers"
for m in QtCore QtTest QtDBus; do flags="$flags -I$headers/$m"; done
$moc localemanager.h -o moc_localemanager.cpp
$moc tst_language.cpp -o tst_language.moc
# shellcheck disable=SC2086
c++ $flags tst_language.cpp localemanager.cpp moc_localemanager.cpp keptlanguage.cpp -o test -lQt6Core -lQt6Test -lQt6DBus
QT_FORCE_STDERR_LOGGING=1 ./test
