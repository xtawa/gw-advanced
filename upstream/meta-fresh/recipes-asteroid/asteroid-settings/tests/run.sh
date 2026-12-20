#!/bin/sh
# run.sh <asteroid-settings> <qml-asteroid>: runs tst_soundpage.qml with the page and the
# controls at the SRCREVs of the recipes. Needs qmltestrunner of Qt 6 and patch.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
settings=$(cd "$1" && pwd)
controls=$(cd "$2" && pwd)/src/controls/qml
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$settings" "$tmp/settings"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/settings" < "$p"
done
mkdir -p "$tmp/test"
cp "$here/tst_soundpage.qml" "$tmp/settings/src/qml/SoundPage.qml" "$tmp/test"
module() {
    mkdir -p "$tmp/imports/$1"
    cd "$tmp/imports/$1"
    {
        echo "module $1" | tr / .
        shift
        for t in "$@"; do echo "${t% *} 1.0 ${t##* }.qml"; done
    } > qmldir
}
module org/asteroid/controls "singleton Dims Dims" "Label Label" "Icon Icon" "IconButton IconButton" "IntSelector IntSelector" "ListRow ListRow" "HighlightBar HighlightBar"
cp "$controls/IntSelector.qml" "$controls/ListRow.qml" .
echo 'pragma Singleton
import QtQuick
QtObject { function w(p) { return 4.5 * p } function h(p) { return 4.5 * p } function l(p) { return 4.5 * p } }' > Dims.qml
echo 'import QtQuick
Text { color: "white" }' > Label.qml
echo 'import QtQuick
Item { property string name }' > Icon.qml
echo 'import QtQuick
MouseArea { property string iconName }' > IconButton.qml
echo 'import QtQuick
Item { signal clicked(); property bool forcePressed }' > HighlightBar.qml
module org/asteroid/settings "VolumeControl VolumeControl"
# As the real one: a change is told at once
echo 'import QtQuick
QtObject { property bool available: true; property int media: 60; property int notification: 70; property int assistant: 80; property int alarm: 80
property var samples: []; function sample(name) { samples = samples.concat(name) } }' > VolumeControl.qml
module Nemo/Configuration "ConfigurationValue ConfigurationValue"
echo 'import QtQuick
QtObject { property string key; property var defaultValue; property var value: 0 }' > ConfigurationValue.qml
cd "$tmp"
LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software "$runner" -import "$tmp/imports" -input "$tmp/test/tst_soundpage.qml"
