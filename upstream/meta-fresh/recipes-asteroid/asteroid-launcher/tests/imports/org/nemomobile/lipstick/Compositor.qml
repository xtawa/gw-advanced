import QtQuick

Item {
    property bool homeActive
    signal displayOn()
    signal displayOff()
    signal displayAboutToBeOn()
    signal windowAdded(var window)
    signal windowRaised(var window)
    signal windowRemoved(var window)
    signal homeRequested(var request)
    function windowForId(id) { return null }
}
