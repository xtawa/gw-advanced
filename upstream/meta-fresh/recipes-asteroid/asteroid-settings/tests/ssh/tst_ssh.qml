import QtQuick
import QtTest
import Fake

// The pages for SSH, with the real controls and a service that is made up
Item {
    id: root
    width: 450
    height: 450

    property var layerStack: QtObject {
        property var pushed: []
        function push(component, properties) { pushed = pushed.concat([properties]) }
    }

    Loader { id: loader; anchors.fill: parent }

    TestCase {
        name: "SSH"
        when: windowShown

        property var page: loader.item

        function all(item, test, found) {
            found = found || []
            if (test(item))
                found.push(item)
            for (var i = 0; i < (item.children || []).length; i++)
                all(item.children[i], test, found)
            return found
        }
        function shown(item) { return item.visible && item.width > 0 }
        function row(id) {
            var rows = all(page, i => i.rowMargin !== undefined && i.text !== undefined && shown(i) && (i.text === qsTrId(id) || i.text === id || i.text.indexOf(qsTrId(id) + "<") === 0 || i.text.indexOf(id + "<") === 0))
            compare(rows.length, 1, id)
            return rows[0]
        }
        function hasText(id) { return all(page, i => i.text !== undefined && shown(i) && String(i.text).indexOf(qsTrId(id)) >= 0).length > 0 }
        function tap(item) {
            // laid out
            wait(60)
            var flick = all(page, i => i.flickableDirection !== undefined && shown(i) && all(i, j => j === item).length > 0)[0]
            flick.contentY = Math.max(0, item.mapToItem(flick.contentItem, 0, 0).y - 200)
            wait(0)
            mouseClick(item, item.width / 2, item.height / 2)
            wait(0)
        }
        function fields() { return all(page, i => i.echoMode !== undefined && i.previewText !== undefined) }
        function open(source, properties) {
            loader.setSource(source, properties || {})
            compare(loader.status, Loader.Ready)
            wait(50)
        }
        function init() {
            failOnWarning(/TypeError|ReferenceError/)
            Fake.reset()
            layerStack.pushed = []
            loader.source = ""
        }
        function last() { return JSON.stringify(Fake.calls.slice(-1)[0]) }

        function test_enabled() {
            open("SshPage.qml")
            compare(Fake.calls, [["query"]])
            compare(row("id-ssh-page").checked, true)
            tap(row("id-ssh-page"))
            verify(hasText("id-ssh-ask-off"))
            tap(row("id-ssh-cancel"))
            compare(Fake.calls, [["query"], ["query"]])
            verify(!hasText("id-ssh-ask-off"))
            tap(row("id-ssh-page"))
            // Asked at the tap, and the text follows the answer
            compare(last(), '["query"]')
            Fake.sessions = 2
            verify(all(page, i => i.text === qsTrId("id-ssh-ask-off-sessions").arg(2) && shown(i)).length === 1)
            tap(row("id-ssh-switch-off"))
            compare(last(), '["setEnabled",false]')
            // As long as the service has not said so, the switch stays
            compare(row("id-ssh-page").checked, true)
            Fake.enabled = false
            compare(row("id-ssh-page").checked, false)
            compare(row("id-ssh-login").enabled, false)
            tap(row("id-ssh-page"))
            compare(last(), '["setEnabled",true]')
        }

        function test_login() {
            open("SshPage.qml")
            verify(!hasText("id-ssh-login-open"))
            tap(row("id-ssh-login"))
            verify(hasText("id-ssh-ask-login-open") && !hasText("id-ssh-ask-login"))
            compare(Fake.calls.length, 1)
            tap(row("id-ssh-switch-on"))
            compare(last(), '["setPasswordLogin",true]')
            Fake.passwordLogin = true
            verify(hasText("id-ssh-login-open"))
            Fake.passwordSet = true
            verify(!hasText("id-ssh-login-open"))
            tap(row("id-ssh-login"))
            compare(last(), '["setPasswordLogin",false]')
            Fake.passwordLogin = false
            tap(row("id-ssh-login"))
            verify(hasText("id-ssh-ask-login") && !hasText("id-ssh-ask-login-open"))
            tap(row("id-ssh-switch-on"))
            compare(last(), '["setPasswordLogin",true]')
            Fake.done("AddKey", "Exists")
            verify(!hasText("id-ssh-failed"))
            Fake.done("SetPasswordLogin", "Failed")
            verify(hasText("id-ssh-failed"))
            Fake.done("SetPasswordLogin", "")
            verify(!hasText("id-ssh-failed"))
        }

        function test_login_comes_with_ssh() {
            Fake.enabled = false
            Fake.passwordLogin = true
            open("SshPage.qml")
            tap(row("id-ssh-page"))
            verify(hasText("id-ssh-ask-login-open"))
            compare(Fake.calls.length, 1)
            tap(row("id-ssh-switch-on"))
            compare(last(), '["setEnabled",true]')
            Fake.calls = []
            Fake.passwordSet = true
            tap(row("id-ssh-page"))
            compare(last(), '["setEnabled",true]')
        }

        function test_password_gone_while_asking() {
            Fake.passwordSet = true
            open("SshPage.qml")
            tap(row("id-ssh-login"))
            verify(hasText("id-ssh-ask-login"))
            Fake.passwordSet = false
            tap(row("id-ssh-switch-on"))
            compare(Fake.calls.length, 1)
            verify(hasText("id-ssh-ask-login-open"))
            tap(row("id-ssh-switch-on"))
            compare(last(), '["setPasswordLogin",true]')
        }

        function test_not_running() {
            Fake.running = false
            open("SshPage.qml")
            for (var id of ["id-ssh-page", "id-ssh-login", "id-ssh-password", "id-ssh-keys"])
                compare(row(id).enabled, false, id)
        }

        function test_pages() {
            open("SshPage.qml")
            tap(row("id-ssh-password"))
            tap(row("id-ssh-keys"))
            compare(layerStack.pushed.length, 2)
            verify(layerStack.pushed[0].ssh !== undefined)
        }

        function test_password() {
            open("SshPasswordPage.qml", { ssh: Fake, pop: () => Fake.calls = Fake.calls.concat([["pop"]]) })
            var f = fields()
            compare(f.length, 2)
            for (var field of f) {
                compare(field.echoMode, TextInput.Password)
                compare(field.passwordMaskDelay, 0)
                verify(field.inputMethodHints & Qt.ImhSensitiveData && field.inputMethodHints & Qt.ImhHiddenText
                       && field.inputMethodHints & Qt.ImhNoPredictiveText)
            }
            for (var bad of ["", "short", " leading1", "trailing1 ", "zażółć gęślą", "x".repeat(65)]) {
                f[0].text = f[1].text = bad
                compare(row("id-ssh-password-set").enabled, false, bad)
                verify(hasText("id-ssh-password-rules"))
            }
            f[0].text = "Correct horse 9"
            f[1].text = "Correct horse 8"
            compare(row("id-ssh-password-set").enabled, false)
            verify(hasText("id-ssh-password-differ"))
            for (var good of ["12345678", "x".repeat(64), "Correct horse 9"]) {
                f[0].text = f[1].text = good
                compare(row("id-ssh-password-set").enabled, true, good)
            }
            verify(all(page, i => i.text === qsTrId("id-ssh-password-remove") && shown(i)).length === 0)
            tap(row("id-ssh-password-set"))
            compare(last(), '["setPassword","Correct horse 9"]')
            Fake.done("SetPassword", "BadPassword")
            verify(hasText("id-ssh-failed"))
            compare(f[0].text, "Correct horse 9")
            Fake.done("SetPassword", "")
            compare(f[0].text + f[1].text, "")
            compare(last(), '["pop"]')
            Fake.passwordSet = true
            wait(50)
            tap(row("id-ssh-password-remove"))
            verify(hasText("id-ssh-ask-remove-password"))
            tap(row("id-ssh-remove"))
            compare(last(), '["removePassword"]')
        }

        function test_keys() {
            Fake.keys = [
                { account: "root", id: "SHA256:" + "a".repeat(43), type: "ssh-ed25519 256", name: "service", fixed: true },
                { account: "ceres", id: "SHA256:" + "b".repeat(43), type: "ssh-rsa 3072", name: "<b>&x", fixed: false }
            ]
            open("SshKeysPage.qml", { ssh: Fake })
            compare(row("service (root)").enabled, false)
            verify(hasText("id-ssh-key-fixed"))
            var own = all(page, i => i.rowMargin !== undefined && i.text.indexOf("&lt;b>&amp;x (ceres)") === 0)
            compare(own.length, 1)
            tap(own[0])
            verify(all(page, i => i.text === qsTrId("id-ssh-ask-remove-key").arg("<b>&x") && shown(i)).length === 1)
            verify(!hasText("id-ssh-last-key"))
            tap(row("id-ssh-remove"))
            compare(last(), JSON.stringify(["removeKey", "ceres", "SHA256:" + "b".repeat(43)]))
            // The keys change while it is asked
            tap(own[0])
            Fake.keys = [Fake.keys[1], Object.assign({}, Fake.keys[1], { id: "SHA256:" + "e".repeat(43), name: "new" })]
            wait(50)
            Fake.calls = []
            tap(row("id-ssh-remove"))
            compare(last(), JSON.stringify(["removeKey", "ceres", "SHA256:" + "b".repeat(43)]))
            Fake.keys = [Fake.keys[0]]
            wait(0)
            tap(all(page, i => i.rowMargin !== undefined && i.text.indexOf("&lt;b>") === 0)[0])
            verify(hasText("id-ssh-last-key"))
            tap(row("id-ssh-cancel"))
            Fake.passwordLogin = true
            tap(all(page, i => i.rowMargin !== undefined && i.text.indexOf("&lt;b>") === 0)[0])
            verify(!hasText("id-ssh-last-key"))
            tap(row("id-ssh-cancel"))
            tap(row("id-ssh-key-add"))
            compare(layerStack.pushed.length, 1)
        }

        function test_add() {
            var one = { line: "ssh-ed25519 AAAA", id: "SHA256:" + "c".repeat(43), type: "ssh-ed25519" }
            var two = { line: "ssh-rsa BBBB", id: "SHA256:" + "d".repeat(43), type: "ssh-rsa" }
            open("SshAddKeyPage.qml", { ssh: Fake, pop: () => Fake.calls = Fake.calls.concat([["pop"]]) })
            compare(row("id-ssh-github-search").enabled, false)
            fields()[0].text = " octocat "
            tap(row("id-ssh-github-search"))
            compare(last(), '["find","octocat"]')
            Fake.found("octocat", [], "none")
            verify(hasText("id-ssh-github-none"))
            // The answer for another name, or that nobody waits for
            tap(row("id-ssh-github-search"))
            fields()[0].text = "other"
            Fake.found("octocat", [one], "")
            wait(0)
            verify(!hasText("id-ssh-github-compare"))
            fields()[0].text = "octocat"
            Fake.found("octocat", [one], "")
            wait(0)
            verify(!hasText("id-ssh-github-compare"))
            tap(row("id-ssh-github-search"))
            Fake.found("octocat", [one, two], "")
            wait(0)
            verify(hasText("id-ssh-github-compare") && !hasText("id-ssh-github-none"))
            // Nothing is chosen before somebody does it
            compare(row("id-ssh-key-add").enabled, false)
            var found = all(page, i => i.rowMargin !== undefined && i.checked !== undefined && shown(i))
            compare(found.map(f => f.checked), [false, false])
            tap(found[0])
            tap(found[1])
            tap(found[0])
            compare(row("id-ssh-key-add").enabled, true)
            tap(row("id-ssh-key-add"))
            compare(last(), '["addKey","root","ssh-rsa BBBB","octocat@github"]')
            Fake.done("AddKey", "WeakKey")
            verify(hasText("id-ssh-key-weak"))
            // Two, for the other account, one after the other
            tap(row("id-ssh-account"))
            tap(found[0])
            Fake.calls = []
            tap(row("id-ssh-key-add"))
            compare(Fake.calls, [["addKey", "ceres", "ssh-ed25519 AAAA", "octocat@github"]])
            // It is for the account it was begun for
            compare(row("id-ssh-account").enabled, false)
            compare(fields()[0].readOnly, true)
            page.account = "root"
            Fake.done("AddKey", "")
            compare(Fake.calls.length, 2)
            compare(last(), '["addKey","ceres","ssh-rsa BBBB","octocat@github"]')
            Fake.done("AddKey", "")
            compare(last(), '["pop"]')
            // Keys of one name are not left for another
            fields()[0].text = "octocats"
            wait(0)
            compare(all(page, i => i.text === qsTrId("id-ssh-key-add") && i.rowMargin !== undefined && shown(i)).length, 0)
        }

        function test_fits_data() {
            return [
                { tag: "main", source: "SshPage.qml" }, { tag: "password", source: "SshPasswordPage.qml" },
                { tag: "keys", source: "SshKeysPage.qml" }, { tag: "add", source: "SshAddKeyPage.qml" }
            ]
        }
        function test_fits(data) {
            Fake.keys = [{ account: "ceres", id: "SHA256:" + "W".repeat(43), type: "ecdsa-sha2-nistp256 256", name: "W".repeat(64), fixed: true }]
            Fake.passwordSet = true
            Fake.passwordLogin = true
            open(data.source, data.tag === "main" ? {} : { ssh: Fake })
            if (data.tag === "add") {
                fields()[0].text = "x"
                page.searching = true
                Fake.found("x", [{ line: "x", id: "SHA256:" + "W".repeat(43), type: "ecdsa-sha2-nistp256" }], "")
            }
            wait(50)
            for (var r of all(page, i => i.rowMargin !== undefined && i.text !== undefined && shown(i))) {
                var label = all(r, i => i.lineCount !== undefined && i.text === r.text)[0]
                verify(label.contentHeight <= r.height, r.text + ": " + label.contentHeight + " in " + r.height)
                verify(label.contentWidth <= label.width + 1, r.text + " is too wide")
            }
        }
    }
}
