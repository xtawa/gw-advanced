#!/bin/sh
# run.sh <asteroid-alarmclock>: runs tst_alarm.qml with the alarm presenter at the SRCREV
# of the recipe, where a minute takes a second. Needs qmltestrunner of Qt 6 and patch.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
alarm=$(cd "$1" && pwd)
runner=$(command -v qmltestrunner-qt6 || command -v qmltestrunner)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$alarm" "$tmp/alarm"
for p in "$here"/../files/*.patch; do
    patch -s -p1 -d "$tmp/alarm" < "$p"
done
mkdir -p "$tmp/test"
cp "$here/tst_alarm.qml" "$tmp/test"
sed -e 's/interval: 120000/interval: 2000/' -e 's/interval: 30000/interval: 500/' -e 's/interval: 1500/interval: 100/' \
    "$tmp/alarm/alarmpresenter/main.qml" > "$tmp/test/AlarmPresenter.qml"
module() {
    mkdir -p "$tmp/imports/$1"
    cd "$tmp/imports/$1"
    {
        echo "module $1" | tr / .
        shift
        for t in "$@"; do echo "${t% *} 1.0 ${t##* }.qml"; done
    } > qmldir
}
module org/asteroid/controls "singleton Dims Dims" "Label Label" "IconButton IconButton" "StatusPage StatusPage" "Application Application"
echo 'pragma Singleton
import QtQuick
QtObject { property real iconButtonMargin: 13 
function w(p) { return 4.5 * p } function h(p) { return 4.5 * p } function l(p) { return 4.5 * p } }' > Dims.qml
echo 'import QtQuick
Text { }' > Label.qml
echo 'import QtQuick
MouseArea { property string iconName; width: 90; height: 90 }' > IconButton.qml
echo 'import QtQuick
Item { property string icon }' > StatusPage.qml
echo 'import QtQuick
Item { property bool overridesSystemGestures; property bool leftIndicVisible; property bool topIndicVisible; property color centerColor; property color outerColor
property QtObject window: QtObject { property int closed: 0; function close() { closed++ } } }' > Application.qml
module Nemo/Alarms "AlarmsModel AlarmsModel" "AlarmHandler AlarmHandler" "Alarm Alarm"
echo 'import QtQuick
ListModel { }' > AlarmsModel.qml
echo 'import QtQuick
QtObject { property var activeDialogs: []; property bool dialogOnScreen; signal error(string message) }' > AlarmHandler.qml
echo 'import QtQuick
QtObject { enum T { Calendar, Clock, Countdown } }' > Alarm.qml
module Nemo/Configuration "ConfigurationValue ConfigurationValue"
echo 'import QtQuick
QtObject { property string key; property var defaultValue; property var value: defaultValue }' > ConfigurationValue.qml
module Nemo/DBus "DBusInterface DBusInterface" "DBus DBus"
echo 'import QtQuick
QtObject { property int bus; property string service; property string path; property string iface; property bool signalsEnabled; property var calls: []
function call(name) { calls = calls.concat(name) } }' > DBusInterface.qml
echo 'import QtQuick
QtObject { enum B { SessionBus, SystemBus } }' > DBus.qml
module Nemo/Ngf "NonGraphicalFeedback NonGraphicalFeedback" "singleton Played Played"
echo 'import QtQuick
QtObject { property string event; function play() { Played.events = Played.events.concat(event) } function stop() { Played.events = Played.events.concat("-" + event) } }' > NonGraphicalFeedback.qml
echo 'pragma Singleton
import QtQuick
QtObject { property var events: [] }' > Played.qml
cd "$tmp"
LC_ALL=C.UTF-8 QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software "$runner" -import "$tmp/imports" -input "$tmp/test/tst_alarm.qml"
