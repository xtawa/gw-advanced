pragma Singleton
import QtQuick

QtObject {
    property QtObject compositor: QtObject {
        property int screenOrientation: Qt.PrimaryOrientation
        property bool homeActive: true
        property var closed: []
        function closeClientForWindowId(id) { closed.push(id) }
        function setAmbientUpdatesEnabled(enabled) { }
    }
}
