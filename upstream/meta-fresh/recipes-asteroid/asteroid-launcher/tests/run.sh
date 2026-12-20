#!/bin/sh
# run.sh <asteroid-launcher> <qml-asteroid>: runs tst_powerkey.qml with the launcher's
# QML at the SRCREV of the recipe. Needs qmltestrunner of Qt 6 and patch.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$1" && pwd)
controls=$(cd "$2" && pwd)/src/controls/qml
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$launcher" "$tmp/launcher"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/launcher" < "$p"
done
qml=$tmp/launcher/src/qml
mkdir -p "$tmp/test/compositor"
cp "$here"/*.qml "$qml"/compositor/compositor.qml "$qml"/misc/PanelsGrid.qml "$qml"/misc/*.js "$tmp/test"
cp "$qml"/compositor/WindowWrapperBase.qml "$tmp/test/compositor"
echo 'import QtQuick; ShaderEffect { property real smoothness; property bool keepInner; visible: false }' > "$tmp/test/compositor/CircleMaskShader.qml"
for f in notifications/NotificationPreview system/ShutdownScreen connectivity/BluetoothAgent; do
    mkdir -p "$tmp/test/${f%/*}"
    echo 'import QtQuick; Item {}' > "$tmp/test/$f.qml"
done
cp -r "$here/imports" "$tmp/imports"
cp "$controls/BorderGestureArea.qml" "$tmp/imports/org/asteroid/controls"
LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software "$runner" -import "$tmp/imports" -input "$tmp/test/tst_powerkey.qml"
