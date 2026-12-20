// The volumes against a real PulseAudio, a real dconf and a session bus of their own.

#include <MDConfItem>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "streamvolumes.h"

static const char *const KEY = "/desktop/asteroid/pre-mute-level";
static const QStringList ROLES { "x-maemo", "x-notification", "x-assistant", "x-alarm", "x-system" };

struct Input {
    int volume = -1;
    bool muted = false;
    QString index;
};

class tst_Volumes : public QObject
{
    Q_OBJECT

    QTemporaryDir state;
    QProcess pulse;
    QList<QProcess *> players;

    void start(bool restore = true, const QByteArray &media = "-13.32")
    {
        QFile table(state.filePath("table"));
        QVERIFY(table.open(QFile::WriteOnly | QFile::Truncate));
        table.write("sink-input-by-media-role:x-maemo " + media + "\n");
        table.write("sink-input-by-media-role:x-notification -9.3\nsink-input-by-media-role:x-assistant -5.8\n"
                    "sink-input-by-media-role:x-alarm -5.8\nsink-input-by-media-role:x-system -9.3\n");
        table.close();

        const QString modules = qEnvironmentVariable("PULSE_MODULES"), tables = qEnvironmentVariable("PULSE_TABLES");
        QStringList arguments { "-n", "--exit-idle-time=-1", "--use-pid-file=no", "--daemonize=no" };
        if (!modules.isEmpty())
            arguments << "-p" << modules;
        arguments << "--load=module-native-protocol-unix" << "--load=module-dbus-protocol";
        if (!modules.isEmpty()) {
            // Those of the watch, with the main volume
            arguments << "--load=module-meego-parameters cache=0 use_voice=false directory=" + tables
                      << "--load=module-meego-mainvolume listening_time_notifier_conf=" + tables + "/notifier.conf";
        }
        arguments << "--load=module-null-sink";
        if (restore) {
            arguments << (modules.isEmpty() ? "--load=module-stream-restore" : "--load=module-stream-restore-nemo use_voice=false restore_device=no route_table=" + state.filePath("table"))
                + " restore_muted=yes fallback_table=" + state.filePath("table");
        }
        pulse.start("pulseaudio", arguments);
        QVERIFY(pulse.waitForStarted());
        QTRY_VERIFY(QDBusConnection::sessionBus().interface()->isServiceRegistered("org.pulseaudio.Server"));
        QTRY_VERIFY(pactl({ "info" }).contains("Server Name"));
    }

    void stop()
    {
        for (QProcess *player : std::as_const(players)) {
            player->kill();
            player->waitForFinished();
            delete player;
        }
        players.clear();
        if (pulse.state() != QProcess::NotRunning) {
            pulse.terminate();
            pulse.waitForFinished();
        }
        QTRY_VERIFY(!QDBusConnection::sessionBus().interface()->isServiceRegistered("org.pulseaudio.Server"));
    }

    static QString pactl(const QStringList &arguments)
    {
        QProcess process;
        process.start("pactl", arguments);
        process.waitForFinished();
        return QString::fromUtf8(process.readAllStandardOutput());
    }

    void play(const QString &role)
    {
        QProcess *player = new QProcess;
        player->start("pacat", { "--playback", "--property=media.role=" + role, "/dev/zero" });
        players.append(player);
        QTRY_VERIFY(input(role).volume >= 0);
    }

    // The stream that came last
    static Input input(const QString &role)
    {
        Input found;
        for (const QString &text : pactl({ "list", "sink-inputs" }).split("Sink Input #").mid(1)) {
            if (!text.contains("media.role = \"" + role + "\""))
                continue;
            static const QRegularExpression volume("Volume:.*?(\\d+)%");
            found.index = text.section('\n', 0, 0);
            found.volume = volume.match(text).captured(1).toInt();
            found.muted = text.contains("Mute: yes");
        }
        return found;
    }

    static void key(int value) { MDConfItem(KEY).set(value); }

    // By another process: our own write is known at once
    static void elsewhere(int value) { QProcess::execute("dconf", { "write", KEY, QString::number(value) }); }

private slots:
    void initTestCase() { qputenv("LC_ALL", "C.UTF-8"); }

    void init()
    {
        // Each with a state of its own
        QDir(qEnvironmentVariable("XDG_CONFIG_HOME") + "/pulse").removeRecursively();
        key(0);
    }

    void cleanup() { stop(); }

    void levels()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        QTRY_COMPARE(volumes.notification(), 70);
        QTRY_COMPARE(volumes.assistant(), 80);
        QTRY_COMPARE(volumes.alarm(), 80);
        QVERIFY(!volumes.muted());

        for (const QString &role : ROLES)
            play(role);
        volumes.setNotification(30);
        volumes.setAlarm(0);
        QCOMPARE(volumes.alarm(), 10);
        QTRY_COMPARE(input("x-notification").volume, 30);
        QTRY_COMPARE(input("x-alarm").volume, 10);
        QCOMPARE(input("x-maemo").volume, 60);
        QCOMPARE(input("x-assistant").volume, 80);
        volumes.setMedia(45);
        QTRY_COMPARE(input("x-maemo").volume, 45);
        QCOMPARE(input("x-notification").volume, 30);
    }

    void othersChangeThem()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        QSignalSpy spy(&volumes, &StreamVolumes::volumesChanged);
        pactl({ "set-sink-input-volume", input("x-maemo").index, "25%" });
        QTRY_COMPARE(volumes.media(), 25);
        QVERIFY(spy.count() > 0);
        QCOMPARE(volumes.notification(), 70);
    }

    void muteLeavesTheAlarmAndTheLevels()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.alarm(), 80);
        for (const QString &role : ROLES)
            play(role);
        volumes.setMuted(true);
        QVERIFY(volumes.muted());
        for (const QString &role : ROLES)
            QTRY_COMPARE(input(role).muted, role != "x-alarm");
        QCOMPARE(input("x-maemo").volume, 60);
        QCOMPARE(MDConfItem(KEY).value().toInt(), 60);
        // One that comes later
        play("x-notification");
        QTRY_VERIFY(input("x-notification").muted);
        volumes.setMuted(false);
        for (const QString &role : ROLES)
            QTRY_VERIFY(!input(role).muted);
        QCOMPARE(input("x-maemo").volume, 60);
        QCOMPARE(volumes.media(), 60);
    }

    void muteWithoutALevelToComeBackTo()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        volumes.setMedia(0);
        volumes.setMuted(true);
        QVERIFY(volumes.muted());
        QTest::qWait(200);
        QCOMPARE(volumes.media(), 0);
        volumes.setMuted(false);
        QVERIFY(!volumes.muted());
        QCOMPARE(volumes.media(), 0);
    }

    // asteroid-btsyncd, and the settings as they were: the key, and the main volume to 0
    void aMuteOfTheOldKind()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        play("x-notification");
        const QString media = input("x-maemo").index;
        QSignalSpy spy(&volumes, &StreamVolumes::mutedChanged);
        elsewhere(60);
        pactl({ "set-sink-input-volume", media, "0%" });
        QTRY_VERIFY(volumes.muted());
        QVERIFY(spy.count() > 0);
        QTRY_VERIFY(input("x-notification").muted);
        QTRY_COMPARE(input("x-maemo").volume, 60);
        QCOMPARE(volumes.media(), 60);
        QVERIFY(input("x-maemo").muted);
        // And back
        elsewhere(0);
        pactl({ "set-sink-input-volume", media, "60%" });
        QTRY_VERIFY(!input("x-maemo").muted);
        QTRY_VERIFY(!input("x-notification").muted);
        QCOMPARE(volumes.media(), 60);
    }

    // The same, but the volume is heard of first
    void aMuteOfTheOldKindTheOtherWayRound()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        pactl({ "set-sink-input-volume", input("x-maemo").index, "0%" });
        QTRY_COMPARE(volumes.media(), 0);
        elsewhere(60);
        QTRY_COMPARE(volumes.media(), 60);
        QVERIFY(volumes.muted());
        QTRY_COMPARE(input("x-maemo").volume, 60);
    }

    // The slider of the settings or of the phone to 0: the key, and the volume at once
    void toNothingWhileMuted()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        const QString media = input("x-maemo").index;
        volumes.setMuted(true);
        QTest::qWait(300);
        QProcess::startDetached("sh", { "-c", QString("dconf write %1 0; pactl set-sink-input-volume %2 0%").arg(KEY, media) });
        QTRY_VERIFY(!volumes.muted());
        QTest::qWait(1500);
        QCOMPARE(volumes.media(), 0);
        QVERIFY(!volumes.muted());
        // And when the volume comes long before
        volumes.setMedia(60);
        volumes.setMuted(true);
        QTest::qWait(300);
        QProcess::startDetached("sh", { "-c", QString("pactl set-sink-input-volume %2 0%; sleep 0.2; dconf write %1 0").arg(KEY, media) });
        QTRY_VERIFY(!volumes.muted());
        QTest::qWait(1500);
        QCOMPARE(volumes.media(), 0);
    }

    void slowlyOneAfterTheOther_data()
    {
        QTest::addColumn<int>("mutedAt");
        QTest::addColumn<QString>("commands");
        QTest::addColumn<int>("media");
        QTest::addColumn<bool>("muted");
        QTest::newRow("mute, the volume late") << 0 << "dconf write KEY 60; sleep 0.8; VOLUME 0%" << 60 << true;
        QTest::newRow("mute, the key late") << 0 << "VOLUME 0%; sleep 0.8; dconf write KEY 60" << 60 << true;
        QTest::newRow("to 0 while muted, the key late") << 60 << "VOLUME 0%; sleep 0.8; dconf write KEY 0" << 0 << false;
        QTest::newRow("a client to 0 while muted") << 60 << "VOLUME 0%" << 0 << true;
        QTest::newRow("to 0, and muted at once") << 0 << "VOLUME 0%; sleep 0.1; dconf write KEY 1" << 0 << true;
        QTest::newRow("to 0, then a mute of the old kind") << 0 << "VOLUME 0%; sleep 1; dconf write KEY 100; VOLUME 0%" << 0 << true;
        QTest::newRow("muted and back at once") << 0 << "dconf write KEY 60; VOLUME 0%; dconf write KEY 0; VOLUME 60%" << 60 << false;
    }

    void slowlyOneAfterTheOther()
    {
        QFETCH(int, mutedAt);
        QFETCH(QString, commands);
        QFETCH(int, media);
        QFETCH(bool, muted);
        key(mutedAt);
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        QTest::qWait(2600);
        commands.replace("KEY", KEY).replace("VOLUME", "pactl set-sink-input-volume " + input("x-maemo").index);
        QProcess::execute("sh", { "-c", commands });
        QTest::qWait(1500);
        QCOMPARE(volumes.media(), media);
        QCOMPARE(volumes.muted(), muted);
        QCOMPARE(input("x-maemo").muted, muted);
        QCOMPARE(input("x-maemo").volume, media);
    }

    // With the main volume at 0 the phone has nothing to come back to, and takes 100
    void aMuteOfTheOldKindAtNothing()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        volumes.setMedia(0);
        QTest::qWait(300);
        elsewhere(100);
        QTRY_VERIFY(volumes.muted());
        QTRY_COMPARE(MDConfItem(KEY).value().toInt(), 1);
        QCOMPARE(volumes.media(), 0);
        QVERIFY(volumes.muted());
        // Not at the next start either
        stop();
        start();
        QTest::qWait(1000);
        QCOMPARE(volumes.media(), 0);
        volumes.setMuted(false);
        QTest::qWait(1000);
        QCOMPARE(volumes.media(), 0);
    }

    void manyChanges()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        play("x-maemo");
        QSignalSpy spy(&volumes, &StreamVolumes::volumesChanged);
        for (int i = 0; i < 100; i++) {
            volumes.setMedia(i % 2 ? 30 : 70);
            QCOMPARE(volumes.media(), i % 2 ? 30 : 70);
            QTest::qWait(1);
        }
        volumes.setMedia(50);
        // Nothing older is told after it
        spy.clear();
        QTRY_COMPARE(input("x-maemo").volume, 50);
        QTest::qWait(200);
        QCOMPARE(spy.count(), 0);
        QCOMPARE(volumes.media(), 50);
        // And others are heard again
        pactl({ "set-sink-input-volume", input("x-maemo").index, "20%" });
        QTRY_COMPARE(volumes.media(), 20);
    }

    void mutedBeforeTheUpdate()
    {
        key(70);
        start(true, "-20000");
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 70);
        QVERIFY(volumes.muted());
        play("x-maemo");
        QTRY_VERIFY(input("x-maemo").muted);
        QCOMPARE(input("x-maemo").volume, 70);
    }

    void aRestartOfPulseAudio()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        volumes.setAssistant(40);
        volumes.setMuted(true);
        QTest::qWait(300);
        for (int i = 0; i < 3; i++) {
            stop();
            start();
            QTRY_COMPARE(volumes.assistant(), 40);
            play("x-assistant");
            QTRY_VERIFY(input("x-assistant").muted);
            QCOMPARE(input("x-assistant").volume, 40);
        }
        // It may not be there yet
        QTRY_VERIFY((volumes.setAssistant(50), input("x-assistant").volume == 50));
    }

    void pulseAudioComesLater()
    {
        StreamVolumes volumes;
        QTest::qWait(100);
        volumes.setMedia(20);
        volumes.refreshActive();
        QCOMPARE(volumes.media(), 0);
        start();
        QTRY_COMPARE(volumes.media(), 60);
    }

    void withoutTheModule()
    {
        start(false);
        StreamVolumes volumes;
        QTest::qWait(300);
        QCOMPARE(volumes.media(), 0);
        volumes.setMedia(50);
        volumes.setMuted(true);
        volumes.setMuted(false);
        volumes.refreshActive();
        QTest::qWait(100);
        QCOMPARE(volumes.active(), "notification");
    }

    void whatIsHeard()
    {
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        QCOMPARE(volumes.active(), "notification");
        play("x-notification");
        volumes.refreshActive();
        QTest::qWait(200);
        QCOMPARE(volumes.active(), "notification");
        play("x-maemo");
        if (qEnvironmentVariableIsSet("PULSE_MODULES"))
            QTRY_COMPARE(volumes.active(), "media");
        play("x-assistant");
        volumes.refreshActive();
        QTRY_COMPARE(volumes.active(), "assistant");
        play("x-alarm");
        volumes.refreshActive();
        QTRY_COMPARE(volumes.active(), "alarm");
        for (QProcess *player : std::as_const(players)) {
            player->kill();
            player->waitForFinished();
        }
        volumes.refreshActive();
        QTRY_COMPARE(volumes.active(), "notification");
    }

    void theMainVolumeFollows()
    {
        if (!qEnvironmentVariableIsSet("PULSE_MODULES"))
            QSKIP("not those of the watch");
        start();
        StreamVolumes volumes;
        QTRY_COMPARE(volumes.media(), 60);
        QDBusConnection bus = QDBusConnection::connectToPeer("unix:path=" + qEnvironmentVariable("XDG_RUNTIME_DIR") + "/pulse/dbus-socket", "main");
        auto step = [&bus](int set = -1) {
            QDBusMessage call = QDBusMessage::createMethodCall(QString(), "/com/meego/mainvolume2", "org.freedesktop.DBus.Properties", set < 0 ? "Get" : "Set");
            QVariantList arguments { "com.Meego.MainVolume2", "CurrentStep" };
            if (set >= 0)
                arguments << QVariant::fromValue(QDBusVariant(uint(set)));
            call.setArguments(arguments);
            const QDBusMessage reply = bus.call(call);
            return reply.arguments().isEmpty() ? -1 : reply.arguments().first().value<QDBusVariant>().variant().toInt();
        };
        QTRY_COMPARE(step(), 12);
        for (int i = 1; i <= 20; i++) {
            volumes.setMedia(i * 5);
            QTRY_COMPARE(step(), i);
        }
        step(16);
        QTRY_COMPARE(volumes.media(), 80);
        // Muted by what knows only this
        elsewhere(80);
        step(0);
        QTRY_COMPARE(step(), 16);
        QVERIFY(volumes.muted());
        QCOMPARE(volumes.media(), 80);
        QDBusConnection::disconnectFromPeer("main");
    }
};

QTEST_GUILESS_MAIN(tst_Volumes)
#include "tst_volumes.moc"
