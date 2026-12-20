import QtQuick
import QtTest
import Nemo.Alarms
import Nemo.Ngf

// The alarm presenter, with its real main.qml
Item {
    id: root
    width: 450
    height: 450

    Component {
        id: presenter
        AlarmPresenter { anchors.fill: parent }
    }
    Component {
        id: dialogComponent
        QtObject {
            property int type: Alarm.Clock
            property int hour: 7
            property int minute: 5
            property string title
            property bool enabled
            property string answer
            function dismiss() { answer += "dismiss" }
            function snooze() { answer += "snooze" }
            function close() { answer += "close" }
            function save() { answer += "save" }
        }
    }

    TestCase {
        name: "Alarm"
        when: windowShown

        property Item app
        property var dialog
        property var mce
        property var powerKey

        function init() {
            Played.events = []
            app = presenter.createObject(root)
            verify(app !== null)
            dialog = dialogComponent.createObject(root)
            for (var i = 0; i < app.data.length; i++) {
                var o = app.data[i]
                if (o.activeDialogs !== undefined)
                    o.activeDialogs = [dialog]
                if (o.calls !== undefined && o.signalsEnabled)
                    powerKey = o
                else if (o.calls !== undefined)
                    mce = o
            }
            compare(app.alarmDialog, dialog)
        }

        function cleanup() {
            app.destroy()
            dialog.destroy()
            wait(0)
        }

        function count(list, what) {
            return list.filter(function (e) { return e === what }).length
        }

        function test_repeats() {
            wait(1050)
            compare(count(Played.events, "alarm"), 1)
            var tones = count(Played.events, "alarm_tone")
            verify(tones >= 8 && tones <= 12, tones)
            compare(Played.events[0], "alarm")
            // At the start, and before mce forgets it
            compare(mce.calls[0], "req_display_state_on")
            compare(count(mce.calls, "req_display_blanking_pause"), 3)
            compare(dialog.answer, "")
        }

        function ended(answer) {
            compare(dialog.answer, answer)
            compare(app.window.closed, 1)
            compare(count(Played.events, "-alarm"), 1)
            compare(mce.calls[mce.calls.length - 1], "req_display_cancel_blanking_pause")
            var before = Played.events.length, calls = mce.calls.length
            wait(2300)
            compare(Played.events.length, before)
            compare(mce.calls.length, calls)
            compare(dialog.answer, answer)
        }

        function test_dismiss() {
            wait(250)
            mouseClick(app, 30, 225)
            ended("dismiss")
        }

        function test_snooze() {
            mouseClick(app, 420, 225)
            ended("snooze")
        }

        function test_snoozeOfATimer() {
            dialog.type = Alarm.Countdown
            mouseClick(app, 420, 225)
            compare(dialog.enabled, true)
            ended("save")
        }

        function test_powerKey() {
            powerKey.alarm_ui_feedback_ind("other")
            compare(dialog.answer, "")
            powerKey.alarm_ui_feedback_ind("powerkey")
            ended("snooze")
        }

        function test_dismissOfOneThatIsGone() {
            app.alarmDialog = null
            mouseClick(app, 30, 225)
            compare(count(Played.events, "-alarm"), 1)
            compare(app.window.closed, 1)
        }

        function test_anotherHasAllOfItsTime() {
            wait(1200)
            var second = dialogComponent.createObject(root)
            for (var i = 0; i < app.data.length; i++) {
                if (app.data[i].activeDialogs !== undefined)
                    app.data[i].activeDialogs = [second]
            }
            wait(1500)
            compare(second.answer, "")
            tryCompare(second, "answer", "close", 1000)
            compare(dialog.answer, "")
            second.destroy()
        }

        function test_limit() {
            wait(1700)
            compare(dialog.answer, "")
            tryCompare(dialog, "answer", "close", 1000)
            ended("close")
        }
    }
}
