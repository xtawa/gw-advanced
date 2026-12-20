import QtQuick
import QtTest
import Nemo.Ngf

// The sound toggle, with the real QuickPanel.qml and QuickPanelToggle.qml
Item {
    id: root
    width: 450
    height: 450

    // The launcher's context properties. This one is made as StreamVolumes is.
    property QtObject localeManager: QtObject { property string changesObserver }
    property QtObject streamVolumes: QtObject {
        property int media: 60
        property int notification: 70
        property int assistant: 80
        property int alarm: 80
        property bool muted: false
        property string active: "notification"
        property string heard: "notification"
        function refreshActive() { active = heard }
    }

    Loader {
        id: loader
        anchors.fill: parent
        source: "QuickPanel.qml"
    }

    property QtObject grid: QtObject { property int currentVerticalPos }
    property QtObject alwaysOnDisplay: QtObject { property bool value }

    function find(item, test) {
        if (test(item))
            return item
        for (var i = 0; i < item.children.length; i++) {
            var found = find(item.children[i], test)
            if (found)
                return found
        }
        return null
    }

    TestCase {
        name: "QuickPanel"
        when: windowShown

        property Item panel
        property Item toggle

        function init() {
            panel = loader.item
            verify(panel !== null)
            toggle = find(panel, function (i) { return i.rangeBased === true && /sound/.test(i.icon) })
            verify(toggle !== null, "no sound toggle")
            streamVolumes.media = 60
            streamVolumes.notification = 70
            streamVolumes.assistant = 80
            streamVolumes.alarm = 80
            streamVolumes.muted = false
            streamVolumes.active = streamVolumes.heard = "notification"
            // The sample of the one before
            wait(300)
            Played.events = []
            tryCompare(panel, "scrubEventGuard", false)
        }

        function hold() {
            mousePress(toggle, toggle.width / 2, toggle.height / 2)
            tryCompare(toggle, "scrubbing", true)
            compare(panel.activeScrub, true)
        }

        function drag(fraction) {
            // The bar is 70 % of the panel
            mouseMove(panel, panel.width * (0.15 + 0.7 * fraction), panel.height / 2)
        }

        function release() {
            mouseRelease(panel, panel.width / 2, panel.height / 2)
            compare(toggle.scrubbing, false)
        }

        function levels() {
            return [streamVolumes.media, streamVolumes.notification, streamVolumes.assistant, streamVolumes.alarm]
        }

        function test_scrub_data() {
            return [
                { tag: "notification", from: 70, to: 30, levels: [60, 30, 80, 80], sample: true },
                { tag: "media", from: 60, to: 100, levels: [100, 70, 80, 80], sample: false },
                { tag: "assistant", from: 80, to: 0, levels: [60, 70, 0, 80], sample: false },
                { tag: "alarm", from: 80, to: 0, levels: [60, 70, 80, 10], sample: false }
            ]
        }

        function test_scrub(data) {
            streamVolumes.heard = data.tag
            hold()
            compare(panel.soundRole, data.tag)
            // What is heard meanwhile is no matter
            streamVolumes.active = "media"
            drag(0.5)
            drag(data.to / 100)
            compare(levels(), data.levels)
            compare(panel.volume, streamVolumes[data.tag])
            release()
            compare(panel.soundRole, "media")
            wait(250)
            compare(Played.events.includes("notification"), data.sample)
        }

        function test_holdAtAnEarlierPlace() {
            // As far as the last time, but of another volume
            hold()
            drag(0.5)
            compare(streamVolumes.notification, 50)
            release()
            tryCompare(panel, "scrubEventGuard", false)
            streamVolumes.heard = "media"
            hold()
            drag(0.4)
            drag(0.5)
            compare(levels(), [50, 50, 80, 80])
            release()
        }

        function test_tap() {
            mouseClick(toggle, toggle.width / 2, toggle.height / 2)
            compare(streamVolumes.muted, true)
            compare(toggle.checked, false)
            compare(levels(), [60, 70, 80, 80])
            wait(250)
            compare(Played.events, [])
            mouseClick(toggle, toggle.width / 2, toggle.height / 2)
            compare(streamVolumes.muted, false)
            compare(toggle.checked, true)
            tryCompare(Played, "events", ["notification"])
        }

        function test_scrubWhileMuted() {
            streamVolumes.muted = true
            hold()
            drag(0.9)
            compare(streamVolumes.muted, false)
            compare(streamVolumes.notification, 90)
            release()
            compare(streamVolumes.muted, false)
        }

        function test_bezel() {
            mouseWheel(panel, 5, 5, 0, 120)
            compare(levels(), [60, 70, 80, 80])
            streamVolumes.heard = "media"
            hold()
            drag(0.5)
            mouseWheel(panel, 5, 5, 0, 120)
            compare(streamVolumes.media, 60)
            mouseWheel(panel, 5, 5, 0, 60)
            compare(streamVolumes.media, 60)
            mouseWheel(panel, 5, 5, 0, 60)
            compare(streamVolumes.media, 70)
            for (var i = 0; i < 9; i++)
                mouseWheel(panel, 440, 440, 0, -120)
            compare(streamVolumes.media, 0)
            // A finger that lies there changes nothing, one that goes elsewhere does
            mouseMove(panel, panel.width * 0.5 + 5, panel.height / 2)
            compare(streamVolumes.media, 0)
            drag(0.8)
            compare(streamVolumes.media, 80)
            drag(0)
            compare(streamVolumes.media, 0)
            release()
            mouseWheel(panel, 5, 5, 0, 120)
            compare(levels(), [0, 70, 80, 80])
        }

        function test_scrubOfTheAlarmWhileMuted() {
            streamVolumes.muted = true
            streamVolumes.heard = "alarm"
            hold()
            drag(0.5)
            compare(streamVolumes.alarm, 60)
            compare(streamVolumes.muted, true)
            release()
        }

        function test_followsTheVolume() {
            streamVolumes.notification = 20
            compare(panel.volume, 20)
            streamVolumes.active = "media"
            compare(panel.volume, 60)
        }
    }
}
