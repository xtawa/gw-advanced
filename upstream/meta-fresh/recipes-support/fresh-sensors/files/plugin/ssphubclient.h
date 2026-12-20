// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SSPHUBCLIENT_H
#define SSPHUBCLIENT_H

#include <QMap>
#include <QObject>
#include <QSet>
#include <QSocketNotifier>

#include "ssphub.h"

/* Somebody who takes the samples of one sensor or one library */
class SspListener
{
public:
    virtual ~SspListener() {}
    virtual void displayChanged(bool on) = 0;
    virtual void sample(const ssp_sample &) {}
    virtual void message(const ssp_event &) {}
};

/* The hub, shared by the adaptors. Lives in the main thread. */
class SspHubClient : public QObject
{
    Q_OBJECT

public:
    static SspHubClient *instance();

    /* Tells the listener about the display, now and later. */
    void attach(SspListener *listener);
    void detach(SspListener *listener);

    bool startSensor(int type, const char *iio, int period_ms, SspListener *listener);
    void stopSensor(int type);
    bool setPeriod(int type, int period_ms);

    bool startLibrary(int lib, const ssp_profile *profile, SspListener *listener);
    void stopLibrary(int lib);

private slots:
    void displayStatus(const QString &status);

private:
    struct Source {
        ssp_iio iio;
        QSocketNotifier *notifier;
        SspListener *listener;
    };
    struct Library {
        SspListener *listener;
        ssp_profile profile;
        bool hasProfile;
    };

    SspHubClient();
    bool open(int type, const char *iio, SspListener *listener);
    void close(int type);
    void readable(int type);
    void message(const ssp_event &ev);
    static void messageCallback(const ssp_event *ev, void *arg);

    QMap<int, Source> m_sources;
    QMap<int, Library> m_libraries;
    QSet<SspListener *> m_listeners;
    ssp_ctx m_ctx;
    bool m_displayOn;
};

#endif
