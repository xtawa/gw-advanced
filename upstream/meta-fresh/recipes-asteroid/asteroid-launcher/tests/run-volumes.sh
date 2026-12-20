#!/bin/sh
# run-volumes.sh <asteroid-launcher> <mlite>: runs tst_volumes.cpp with the launcher's
# sources at the SRCREV of the recipe. Needs a C++ compiler, patch, Qt 6 with moc, QtTest
# and QtDBus, dconf, PulseAudio with pactl and pacat, and dbus-run-session.
# PULSE_MODULES, PULSE_TABLES: the modules of pulseaudio-modules-nemo and their parameters.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$1" && pwd)
mlite=$(cd "$2" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$launcher" "$tmp/launcher"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/launcher" < "$p"
done
cd "$tmp"
cp "$tmp"/launcher/lipstick/src/volume/streamvolumes.* "$here/tst_volumes.cpp" .
cp "$mlite"/src/mdconf* "$mlite"/src/MDConfItem "$mlite"/src/mlite-global.h .
moc=$(qmake6 -query QT_INSTALL_LIBEXECS)/moc
headers=$(qmake6 -query QT_INSTALL_HEADERS)
flags="-std=c++20 -fPIC -Wall -Wextra ${CXXFLAGS:-} -I. -I$headers $(pkg-config --cflags dconf)"
for m in QtCore QtTest QtDBus; do flags="$flags -I$headers/$m"; done
$moc streamvolumes.h -o moc_streamvolumes.cpp
$moc mdconfitem.h -o moc_mdconfitem.cpp
$moc tst_volumes.cpp -o tst_volumes.moc
# shellcheck disable=SC2086
c++ $flags tst_volumes.cpp streamvolumes.cpp moc_streamvolumes.cpp mdconf.cpp mdconfitem.cpp moc_mdconfitem.cpp \
    -o test -lQt6Core -lQt6Test -lQt6DBus $(pkg-config --libs dconf)
mkdir -p -m 0700 home run config
export HOME="$tmp/home" XDG_RUNTIME_DIR="$tmp/run" XDG_CONFIG_HOME="$tmp/config"
unset PULSE_SERVER PULSE_DBUS_SERVER
QT_FORCE_STDERR_LOGGING=1 dbus-run-session -- ./test ${TESTARGS:-}
