#pragma once
#include <QObject>
#include <QVariant>
class LipstickNotification : public QObject
{
public:
    bool hiddenValue = false, restoredValue = false;
    int urgencyValue = 1;
    QVariantMap hintValues;
    bool hidden() const { return hiddenValue; }
    bool restored() const { return restoredValue; }
    int urgency() const { return urgencyValue; }
    int priority() const { return 0; }
    QString body() const { return "body"; }
    QString summary() const { return "summary"; }
    QVariantMap hints() const { return hintValues; }
};
