#pragma once
#include <QMap>
#include <QObject>
#include <QVariant>
namespace Ngf {
class Client : public QObject
{
public:
    using QObject::QObject;
    inline static QStringList played;
    bool connect() { return true; }
    quint32 play(const QString &event) { played << event; return played.size(); }
    quint32 play(const QString &event, const QMap<QString, QVariant> &) { return play(event); }
    bool stop(quint32) { return true; }
};
}
