#pragma once
#include <QHash>
#include "lipsticknotification.h"
class NotificationManager : public QObject
{
    Q_OBJECT
public:
    inline static const char *HINT_FEEDBACK = "x-nemo-feedback";
    inline static const char *HINT_FEEDBACK_SUPPRESSED = "x-nemo-feedback-suppressed";
    inline static const char *HINT_LED_DISABLED_WITHOUT_BODY_AND_SUMMARY = "x-nemo-led-disabled-without-body-and-summary";
    inline static const char *HINT_DISPLAY_ON = "x-nemo-display-on";
    static NotificationManager *instance() { static NotificationManager manager; return &manager; }
    LipstickNotification *notification(uint id) const { return notifications.value(id); }
    QHash<uint, LipstickNotification *> notifications;
signals:
    void notificationRemoved(uint id);
};
