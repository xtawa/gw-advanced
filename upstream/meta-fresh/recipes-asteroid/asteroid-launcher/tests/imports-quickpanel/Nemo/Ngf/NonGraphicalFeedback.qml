import QtQuick
QtObject { property string event; function play() { Played.events = Played.events.concat(event) } function stop() { } }
