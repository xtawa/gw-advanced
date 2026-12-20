#!/bin/sh
# run-feedback.sh <asteroid-launcher>: runs tst_feedback.cpp with the launcher's sources at
# the SRCREV of the recipe, the rest of it made up. Needs a C++ compiler, patch and Qt 6
# with moc and QtTest.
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
cp "$tmp"/launcher/lipstick/src/notifications/notificationfeedbackplayer.* "$here"/feedback/* "$here/tst_feedback.cpp" .
moc=$(qmake6 -query QT_INSTALL_LIBEXECS)/moc
headers=$(qmake6 -query QT_INSTALL_HEADERS)
flags="-std=c++20 -fPIC -Wall -Wextra ${CXXFLAGS:-} -I. -I$headers"
for m in QtCore QtTest; do flags="$flags -I$headers/$m"; done
$moc notificationfeedbackplayer.h -o moc_notificationfeedbackplayer.cpp
$moc notificationmanager.h -o moc_notificationmanager.cpp
$moc tst_feedback.cpp -o tst_feedback.moc
# shellcheck disable=SC2086
c++ $flags tst_feedback.cpp notificationfeedbackplayer.cpp moc_notificationfeedbackplayer.cpp moc_notificationmanager.cpp \
    -o test -lQt6Core -lQt6Test
QT_FORCE_STDERR_LOGGING=1 ./test
