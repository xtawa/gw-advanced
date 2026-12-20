import QtQuick
// The sound toggles are in the row that does not slide
QtObject { property string key; property var defaultValue; property var value: /fixed/.test(key) ? ["soundToggle", "cinemaToggle"] : /slider/.test(key) ? ["brightnessToggle"] : defaultValue }
