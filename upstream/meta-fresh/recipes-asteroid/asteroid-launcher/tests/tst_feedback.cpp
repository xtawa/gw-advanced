// The sound of a notification, with the launcher's real notificationfeedbackplayer.cpp.

#include <QTest>
#include <ngfclient.h>

#include "notificationfeedbackplayer.h"
#include "notificationmanager.h"

class tst_Feedback : public QObject
{
    Q_OBJECT

    QList<LipstickNotification *> made;

    LipstickNotification *notification(uint id, const QString &feedback)
    {
        LipstickNotification *n = new LipstickNotification;
        made << n;
        if (!feedback.isNull())
            n->hintValues.insert(NotificationManager::HINT_FEEDBACK, feedback);
        NotificationManager::instance()->notifications.insert(id, n);
        return n;
    }

    static void present(NotificationFeedbackPlayer &player, uint id)
    {
        QMetaObject::invokeMethod(&player, "addNotification", Q_ARG(uint, id));
    }

    static void remove(uint id)
    {
        emit NotificationManager::instance()->notificationRemoved(id);
        NotificationManager::instance()->notifications.remove(id);
    }

private slots:
    void init() { Ngf::Client::played.clear(); }
    void cleanup()
    {
        NotificationManager::instance()->notifications.clear();
        qDeleteAll(made);
        made.clear();
    }

    void once_data()
    {
        QTest::addColumn<QString>("feedback");
        QTest::addColumn<QStringList>("played");
        QTest::newRow("normal") << "notif_normal" << QStringList { "notification", "notif_normal" };
        QTest::newRow("strong") << "notif_strong" << QStringList { "notification", "notif_strong" };
        QTest::newRow("call") << "ringtone" << QStringList { "notification", "ringtone" };
        QTest::newRow("silent") << "notif_silent" << QStringList { "notif_silent" };
        QTest::newRow("silent among others") << "press,notif_silent" << QStringList { "press", "notif_silent" };
        QTest::newRow("none asked for") << QString() << QStringList { "notification" };
    }

    void once()
    {
        QFETCH(QString, feedback);
        QFETCH(QStringList, played);
        NotificationFeedbackPlayer player;
        notification(1, feedback);
        present(player, 1);
        QCOMPARE(Ngf::Client::played, played);
        // Changed: felt again, not heard
        Ngf::Client::played.clear();
        present(player, 1);
        played.removeOne("notification");
        QCOMPARE(Ngf::Client::played, played);
        // Another one of the same number
        remove(1);
        Ngf::Client::played.clear();
        notification(1, "notif_normal");
        present(player, 1);
        QCOMPARE(Ngf::Client::played, (QStringList { "notification", "notif_normal" }));
    }

    void none()
    {
        NotificationFeedbackPlayer player;
        notification(1, "notif_strong")->hintValues.insert(NotificationManager::HINT_FEEDBACK_SUPPRESSED, true);
        notification(2, "notif_strong")->restoredValue = true;
        notification(3, "notif_strong")->hiddenValue = true;
        for (uint id = 1; id <= 4; id++)
            present(player, id);
        QCOMPARE(Ngf::Client::played, QStringList());
    }
};

QTEST_GUILESS_MAIN(tst_Feedback)
#include "tst_feedback.moc"
