import QtQuick
import QtTest

// The sound page, with the real SoundPage.qml and IntSelector.qml
Item {
    id: root
    width: 450
    height: 450

    Component {
        id: pageComponent
        SoundPage { anchors.fill: parent }
    }

    function all(item, test, found) {
        if (test(item))
            found.push(item)
        for (var i = 0; i < item.children.length; i++)
            all(item.children[i], test, found)
        return found
    }

    TestCase {
        name: "SoundPage"
        when: windowShown

        property Item page
        property var volumes
        property var key
        property var selectors
        readonly property var names: ["media", "notification", "assistant", "alarm"]

        function init() {
            page = pageComponent.createObject(root)
            verify(page !== null)
            volumes = null
            for (var i = 0; i < page.data.length; i++) {
                if (page.data[i].samples !== undefined)
                    volumes = page.data[i]
                if (page.data[i].defaultValue !== undefined)
                    key = page.data[i]
            }
            selectors = all(page, function (i) { return i.unitMarker !== undefined }, [])
            compare(selectors.length, 4)
        }

        function cleanup() {
            page.destroy()
            wait(0)
        }

        function levels() {
            return [volumes.media, volumes.notification, volumes.assistant, volumes.alarm]
        }

        function test_shown() {
            compare(selectors.map(function (s) { return s.value }), [60, 70, 80, 80])
            compare(selectors.map(function (s) { return s.min }), [0, 0, 0, 10])
            volumes.assistant = 43
            compare(selectors[2].value, 43)
            wait(300)
            compare(volumes.samples, [])
        }

        function test_change_data() {
            return [0, 1, 2, 3].map(function (i) { return { tag: names[i], index: i } })
        }

        function test_change(data) {
            key.value = 60
            selectors[data.index].value = 30
            var expected = [60, 70, 80, 80]
            expected[data.index] = 30
            compare(levels(), expected)
            // The alarm is not muted
            compare(key.value, data.tag === "alarm" ? 60 : 0)
            compare(page.selected, data.tag)
            tryCompare(volumes, "samples", [data.tag])
        }

        function test_oneSampleOfADrag() {
            for (var v = 70; v >= 0; v -= 10)
                selectors[1].value = v
            wait(300)
            compare(volumes.samples, ["notification"])
            compare(volumes.notification, 0)
        }

        function test_mute() {
            mouseClick(page, page.width / 2, 45 + 54)
            compare(key.value, 60)
            compare(page.muted, true)
            compare(levels(), [60, 70, 80, 80])
            mouseClick(page, page.width / 2, 45 + 54)
            compare(key.value, 0)
            volumes.media = 0
            mouseClick(page, page.width / 2, 45 + 54)
            compare(key.value, 1)
            compare(page.muted, true)
        }

        function test_bezel() {
            mouseWheel(page, 0, 0, 0, 120)
            compare(levels(), [70, 70, 80, 80])
            page.selected = "alarm"
            for (var i = 0; i < 9; i++)
                mouseWheel(page, 225, 400, 0, -120)
            compare(levels(), [70, 70, 80, 10])
            mouseWheel(page, 0, 0, 0, 60)
            compare(volumes.alarm, 10)
            mouseWheel(page, 0, 0, 0, 60)
            compare(volumes.alarm, 20)
        }

        function test_notThere() {
            volumes.available = false
            mouseWheel(page, 0, 0, 0, 120)
            compare(levels(), [60, 70, 80, 80])
        }

        function test_scrolls() {
            var flickable = all(page, function (i) { return i.contentY !== undefined }, [])[0]
            tryVerify(function () { return flickable.contentHeight > page.height })
            var touch = touchEvent(page)
            touch.press(1, page, 225, 390).commit()
            for (var y = 380; y > 60; y -= 10) {
                wait(10)
                touch.move(1, page, 225, y).commit()
            }
            touch.release(1, page, 225, 60).commit()
            tryVerify(function () { return flickable.contentY > 100 })
            compare(levels(), [60, 70, 80, 80])
        }
    }
}
