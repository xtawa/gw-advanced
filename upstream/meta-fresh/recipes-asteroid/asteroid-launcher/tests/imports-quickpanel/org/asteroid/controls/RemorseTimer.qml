import QtQuick
Item { property int interval; property int duration; property int gaugeSegmentAmount; property real gaugeStartDegree; property real gaugeEndFromStartDegree; property string action; property string cancelText; signal triggered(); signal cancelled(); function start() { } }
