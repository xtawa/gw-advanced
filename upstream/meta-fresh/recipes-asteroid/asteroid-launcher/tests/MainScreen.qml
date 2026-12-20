import QtQuick
import "desktop.js" as Desktop

// As much of the real one as a button gets to see
Item {
    id: desktop
    property bool aboutToOpen: false
    property bool aboutToClose: false
    property bool aboutToMinimize: false
    property bool displayAmbient: false
    property alias panels: grid

    onAboutToCloseChanged: grid.moveTo(0, 0)
    onAboutToMinimizeChanged: grid.moveTo(0, 1)

    Component.onCompleted: {
        Desktop.desktop = desktop
        Desktop.panelsGrid = grid
    }

    component Indicator: QtObject { function animateFar() { } }
    Indicator { id: rightIndicator }
    Indicator { id: leftIndicator }
    Indicator { id: topIndicator }
    Indicator { id: bottomIndicator }
    Component { id: page; Item { } }

    PanelsGrid {
        id: grid
        anchors.fill: parent
        Component.onCompleted: {
            addPanel(0, 0, page)
            addPanel(0, 1, page)
            addPanel(1, 0, page)
            addPanel(-1, 0, page)
            addPanel(-2, 0, page)
            addPanel(-1, 1, page)
            addPanel(0, -1, page)
            changeAllowedDirections()
        }
    }
}
