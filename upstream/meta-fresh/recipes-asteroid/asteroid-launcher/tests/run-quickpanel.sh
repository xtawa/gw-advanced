#!/bin/sh
# run-quickpanel.sh <asteroid-launcher>: runs tst_quickpanel.qml with the launcher's QML
# at the SRCREV of the recipe. Needs qmltestrunner of Qt 6 and patch.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$1" && pwd)
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$launcher" "$tmp/launcher"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/launcher" < "$p"
done
mkdir "$tmp/test"
cp "$here/tst_quickpanel.qml" "$tmp"/launcher/src/qml/quickpanel/*.qml "$tmp/test"
LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software "$runner" -import "$here/imports-quickpanel" -input "$tmp/test/tst_quickpanel.qml"
