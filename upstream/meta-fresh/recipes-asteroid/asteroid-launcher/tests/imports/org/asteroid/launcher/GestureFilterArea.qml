import QtQuick

Item {
    property bool toTopAllowed
    property bool toBottomAllowed
    property bool toLeftAllowed
    property bool toRightAllowed
    signal swipeMoved(bool horizontal, real delta)
    signal swipeReleased(bool horizontal, real velocity, bool tracing)
}
