#include <QSignalSpy>
#include <QTest>

#include "sshsettings.h"

// With service.py on the bus
class Test : public QObject
{
    Q_OBJECT

    static QList<QVariant> wait(SshSettings &ssh, std::function<void()> call)
    {
        QSignalSpy done(&ssh, &SshSettings::done);
        call();
        return done.wait(5000) ? done.takeFirst() : QList<QVariant>();
    }
    static QList<QVariant> result(const char *method, const char *error) { return { QString(method), QString(error) }; }

private slots:
    void initTestCase()
    {
        SshSettings ssh;
        QTRY_VERIFY_WITH_TIMEOUT((ssh.query(), QTest::qWait(100), ssh.running()), 10000);
    }

    void values()
    {
        SshSettings ssh;
        QVERIFY(!ssh.running() && ssh.keys().isEmpty());
        ssh.query();
        QTRY_VERIFY(ssh.running());
        QVERIFY(ssh.enabled() && !ssh.passwordLogin() && !ssh.passwordSet());
        QCOMPARE(ssh.sessions(), 1);
        QCOMPARE(ssh.hostKey(), "SHA256:host");
    }

    void calls()
    {
        SshSettings ssh, other;
        other.query();
        QTRY_VERIFY(other.running());
        QCOMPARE(wait(ssh, [&] { ssh.setEnabled(false); }), result("SetEnabled", ""));
        QTRY_VERIFY(ssh.running() && !ssh.enabled() && !other.enabled());
        QCOMPARE(wait(ssh, [&] { ssh.setPasswordLogin(true); }), result("SetPasswordLogin", ""));
        QTRY_VERIFY(ssh.passwordLogin() && other.passwordLogin());
        QCOMPARE(wait(ssh, [&] { ssh.setPassword("bad"); }), result("SetPassword", "BadPassword"));
        QVERIFY(!ssh.passwordSet());
        QCOMPARE(wait(ssh, [&] { ssh.setPassword("a good one"); }), result("SetPassword", ""));
        QTRY_VERIFY(ssh.passwordSet() && other.passwordSet());
        QCOMPARE(wait(ssh, [&] { ssh.removePassword(); }), result("RemovePassword", ""));
        QTRY_VERIFY(!ssh.passwordSet());
        QCOMPARE(wait(ssh, [&] { ssh.addKey("root", "line", "name"); }), result("AddKey", ""));
        QTRY_COMPARE(ssh.keys().size(), 1);
        const QVariantMap key = ssh.keys().first().toMap();
        QCOMPARE(key, (QVariantMap { { "account", "root" }, { "id", "SHA256:x" }, { "type", "line" }, { "name", "name" }, { "fixed", true } }));
        QTRY_COMPARE(other.keys().size(), 1);
        QCOMPARE(wait(ssh, [&] { ssh.removeKey("root", "SHA256:x"); }), result("RemoveKey", "Fixed"));
        QVERIFY(!ssh.busy());
    }

    void names_data()
    {
        QTest::addColumn<QString>("name");
        for (const char *name : { "", "-a", "a-", "a--b", "a/b", "../a", "a.b", "a?b", "a#b", "a b", "a%2fb", "ż", "a\nb" })
            QTest::newRow(name) << QString(name);
        QTest::newRow("40") << QString(40, 'a');
    }
    // None of them becomes an address
    void names()
    {
        QFETCH(QString, name);
        SshSettings ssh;
        QSignalSpy found(&ssh, &SshSettings::found);
        ssh.find(name);
        QCOMPARE(found.size(), 1);
        QCOMPARE(found[0][0].toString(), name);
        QCOMPARE(found[0][2].toString(), "name");
    }
};

QTEST_GUILESS_MAIN(Test)
#include "tst_sshsettings.moc"
