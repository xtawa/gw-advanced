#!/bin/sh
# run-ssh.sh <asteroid-settings> <qml-asteroid>: runs ssh/tst_ssh.qml with the pages and the controls
# at the SRCREVs of the recipes, in English and Polish, then sshsettings.cpp with a service that is made up.
# Needs qmltestrunner and lrelease of Qt 6, patch, cmake, dbus-daemon, python3-dbus.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
settings=$(cd "$1" && pwd)
controls=$(cd "$2" && pwd)/src/controls/qml
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner || ls /usr/lib/qt6/bin/qmltestrunner)
lrelease=$(command -v lrelease-qt6 || command -v lrelease || ls /usr/lib/qt6/bin/lrelease)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/settings" "$tmp/test"
cp -r "$settings/src" "$settings/i18n" "$tmp/settings"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/settings" < "$p"
done
cp "$here"/ssh/tst_ssh.qml "$tmp"/settings/src/qml/Ssh*.qml "$tmp/test"
module() {
    mkdir -p "$tmp/imports/$1"
    cd "$tmp/imports/$1"
    {
        echo "module $1" | tr / .
        shift
        for t in "$@"; do echo "${t% *} 1.0 ${t##* }.qml"; done
    } > qmldir
}
module org/asteroid/controls "singleton Dims Dims" "Label Label" "Icon Icon" "HighlightBar HighlightBar" "ListRow ListRow" "LabeledSwitch LabeledSwitch" \
    "LabeledActionButton LabeledActionButton" "OptionCycler OptionCycler" "Switch Switch" "RowSeparator RowSeparator" "PageHeader PageHeader" "TextField TextField"
for c in HighlightBar ListRow LabeledSwitch LabeledActionButton OptionCycler Switch RowSeparator PageHeader; do cp "$controls/$c.qml" .; done
echo 'pragma Singleton
import QtQuick
QtObject { function w(p) { return 4.5 * p } function h(p) { return 4.5 * p } function l(p) { return 4.5 * p } property real defaultFontSize: 31 }' > Dims.qml
cp "$controls/Label.qml" .
echo 'import QtQuick
Item { property string name; property color color }' > Icon.qml
# Without the keyboard
echo 'import QtQuick
TextInput { property string previewText; height: 50 }' > TextField.qml
module org/asteroid/utils "singleton DeviceSpecs DeviceSpecs"
echo 'pragma Singleton
import QtQuick
QtObject { property bool hasRoundScreen: true; property int flatTireHeight: 0 }' > DeviceSpecs.qml
module Fake "singleton Fake Fake"
echo 'pragma Singleton
import QtQuick
QtObject {
    property bool running; property bool busy; property bool enabled; property bool passwordLogin; property bool passwordSet
    property int sessions; property string hostKey; property string address; property var keys; property var calls
    signal done(string method, string error)
    signal found(string name, var keys, string error)
    function reset() { running = true; busy = false; enabled = true; passwordLogin = false; passwordSet = false; sessions = 0
        hostKey = "SHA256:" + "h".repeat(43); address = "address"; keys = []; calls = [] }
    function log(call) { calls = calls.concat([call]) }
    function query() { log(["query"]) }
    function setEnabled(on) { log(["setEnabled", on]) }
    function setPasswordLogin(on) { log(["setPasswordLogin", on]) }
    function setPassword(text) { log(["setPassword", text]) }
    function removePassword() { log(["removePassword"]) }
    function addKey(account, line, name) { log(["addKey", account, line, name]) }
    function removeKey(account, id) { log(["removeKey", account, id]) }
    function find(name) { log(["find", name]) }
}' > Fake.qml
module org/asteroid/settings "SshSettings SshSettings"
echo 'import QtQuick
import Fake
QtObject {
    property bool running: Fake.running; property bool busy: Fake.busy; property bool enabled: Fake.enabled; property bool passwordLogin: Fake.passwordLogin
    property bool passwordSet: Fake.passwordSet; property int sessions: Fake.sessions; property string hostKey: Fake.hostKey; property string address: Fake.address
    property var keys: Fake.keys
    signal done(string method, string error)
    property var forward: Connections { target: Fake; function onDone(method, error) { done(method, error) } }
    function query() { Fake.query() }
    function setEnabled(on) { Fake.setEnabled(on) }
    function setPasswordLogin(on) { Fake.setPasswordLogin(on) }
}' > SshSettings.qml
cd "$tmp"
export LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
for lang in en_GB pl; do
    "$lrelease" -silent -idbased "$tmp/settings/i18n/asteroid-settings.$lang.ts" -qm "$tmp/$lang.qm"
    echo "$lang"
    timeout 120 "$runner" -silent -import "$tmp/imports" -translation "$tmp/$lang.qm" -input "$tmp/test/tst_ssh.qml"
done
cmake -S "$here/ssh" -B "$tmp/build" -DSETTINGS="$tmp/settings" > "$tmp/log" && cmake --build "$tmp/build" >> "$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
dbus-run-session -- sh -c 'export DBUS_SYSTEM_BUS_ADDRESS=$DBUS_SESSION_BUS_ADDRESS
    python3 "$1/ssh/service.py" & service=$!
    timeout 60 "$2/build/tst"; r=$?
    kill $service; exit $r' sh "$here" "$tmp"
