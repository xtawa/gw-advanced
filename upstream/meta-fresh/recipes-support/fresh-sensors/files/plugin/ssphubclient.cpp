// SPDX-License-Identifier: GPL-2.0-or-later
#include "ssphubclient.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QProcess>
#include <logging.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

/* The kernel keeps the watch awake for 300 ms after a message of a library. */
static void holdWakeLock()
{
    static const char lock[] = "sensorfwd_pass_data 1000000000\n";
    static int fd = -2;

    if (fd == -2) {
        char p[256];
        fd = ::open(ssp_path(p, sizeof p, "/sys/power/wake_lock"), O_WRONLY | O_CLOEXEC);
    }
    if (fd >= 0 && ::write(fd, lock, sizeof lock - 1) < 0)
        qCWarning(lcSensorFw) << "wake lock:" << strerror(errno);
}

SspHubClient *SspHubClient::instance()
{
    static SspHubClient *hub = new SspHubClient;
    return hub;
}

SspHubClient::SspHubClient()
    : m_displayOn(true)
{
    memset(&m_ctx, 0, sizeof m_ctx);

    /* A sensorfwd that was killed leaves its sensors running. */
    int ret = ssp_cleanup();
    if (ret)
        qCWarning(lcSensorFw) << "sensor hub:" << strerror(-ret);

    /* AsteroidOS builds sensorfw without its watch on mce, so nothing else puts
     * the adaptors in standby. */
    QDBusConnection bus = QDBusConnection::systemBus();
    bus.connect("com.nokia.mce", "/com/nokia/mce/signal", "com.nokia.mce.signal", "display_status_ind",
                this, SLOT(displayStatus(QString)));
    QDBusMessage get = QDBusMessage::createMethodCall("com.nokia.mce", "/com/nokia/mce/request",
                                                      "com.nokia.mce.request", "get_display_status");
    get.setAutoStartService(false);
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(get), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        QDBusPendingReply<QString> reply = *w;
        if (reply.isValid())
            displayStatus(reply.value());
        w->deleteLater();
    });

    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [this] {
        const QList<int> libraries = m_libraries.keys();
        for (int lib : libraries)
            stopLibrary(lib);
        const QList<int> types = m_sources.keys();
        for (int type : types)
            stopSensor(type);
    });
}

void SspHubClient::attach(SspListener *listener)
{
    m_listeners.insert(listener);
    listener->displayChanged(m_displayOn);
}

void SspHubClient::detach(SspListener *listener)
{
    m_listeners.remove(listener);
}

void SspHubClient::displayStatus(const QString &status)
{
    bool on = status != "off";

    if (on == m_displayOn)
        return;
    m_displayOn = on;
    const QSet<SspListener *> listeners = m_listeners;
    for (SspListener *l : listeners)
        l->displayChanged(on);
}

bool SspHubClient::open(int type, const char *iio, SspListener *listener)
{
    Source s;
    int ret = ssp_iio_open(&s.iio, iio, type, 128);

    if (ret) {
        qCWarning(lcSensorFw) << iio << "open:" << strerror(-ret);
        return false;
    }
    s.listener = listener;
    s.notifier = new QSocketNotifier(s.iio.fd, QSocketNotifier::Read, this);
    connect(s.notifier, &QSocketNotifier::activated, this, [this, type] { readable(type); });
    m_sources.insert(type, s);
    return true;
}

void SspHubClient::close(int type)
{
    if (!m_sources.contains(type))
        return;
    Source s = m_sources.take(type);
    s.notifier->setEnabled(false);
    s.notifier->deleteLater();
    ssp_iio_close(&s.iio);
}

bool SspHubClient::startSensor(int type, const char *iio, int period_ms, SspListener *listener)
{
    if (m_sources.contains(type))
        return false;
    if (!open(type, iio, listener))
        return false;
    int ret = ssp_rate(type, period_ms, 0);
    if (!ret)
        ret = ssp_enable(type, true);
    if (ret) {
        qCWarning(lcSensorFw) << iio << "start:" << strerror(-ret);
        close(type);
        return false;
    }
    return true;
}

void SspHubClient::stopSensor(int type)
{
    int ret = ssp_enable(type, false);

    if (ret)
        qCWarning(lcSensorFw) << "sensor" << type << "stop:" << strerror(-ret);
    close(type);
}

bool SspHubClient::setPeriod(int type, int period_ms)
{
    if (!m_sources.contains(type))
        return true;
    int ret = ssp_rate(type, period_ms, 0);
    if (ret)
        qCWarning(lcSensorFw) << "sensor" << type << "rate:" << strerror(-ret);
    return !ret;
}

bool SspHubClient::startLibrary(int lib, const ssp_profile *profile, SspListener *listener)
{
    if (m_libraries.contains(lib))
        return false;
    if (!m_sources.contains(SSP_SCONTEXT)) {
        memset(&m_ctx, 0, sizeof m_ctx);
        if (!open(SSP_SCONTEXT, "scontext_iio", nullptr))
            return false;
    }
    Library l;
    l.listener = listener;
    l.hasProfile = profile;
    l.profile = profile ? *profile : ssp_profile();
    m_libraries.insert(lib, l);
    int ret = ssp_lib_add(lib, profile);
    if (ret) {
        qCWarning(lcSensorFw) << "library" << lib << "add:" << strerror(-ret);
        m_libraries.remove(lib);
        if (m_libraries.isEmpty())
            close(SSP_SCONTEXT);
        return false;
    }
    return true;
}

void SspHubClient::stopLibrary(int lib)
{
    if (!m_libraries.remove(lib))
        return;
    int ret = ssp_lib_remove(lib);
    if (ret)
        qCWarning(lcSensorFw) << "library" << lib << "remove:" << strerror(-ret);
    if (m_libraries.isEmpty())
        close(SSP_SCONTEXT);
}

void SspHubClient::readable(int type)
{
    if (!m_sources.contains(type))
        return;
    const Source s = m_sources.value(type);
    uint8_t buf[16 * SSP_MAX_DATUM];
    ssize_t n = ::read(s.iio.fd, buf, sizeof buf / s.iio.datum * s.iio.datum);

    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (n <= 0) {
        qCWarning(lcSensorFw) << "sensor" << type << "read:" << (n ? strerror(errno) : "end of file");
        s.notifier->setEnabled(false);
        return;
    }
    for (ssize_t i = 0; i + (ssize_t)s.iio.datum <= n; i += s.iio.datum) {
        ssp_sample v;
        uint64_t timestamp;

        if (!m_sources.contains(type)) /* a listener stopped it */
            return;
        if (type == SSP_SCONTEXT) {
            int len = ssp_ctx_feed(&m_ctx, buf + i, s.iio.payload, &timestamp);
            if (len > 0)
                ssp_ctx_parse(m_ctx.buf, len, timestamp, messageCallback, this);
        } else if (ssp_parse(type, buf + i, s.iio.payload, &v) && v.timestamp) {
            s.listener->sample(v);
        }
    }
}

void SspHubClient::messageCallback(const ssp_event *ev, void *arg)
{
    static_cast<SspHubClient *>(arg)->message(*ev);
}

void SspHubClient::message(const ssp_event &ev)
{
    if (ev.kind == SSP_EV_RESET) {
        /* The driver turns its own sensors on again, and nothing else. */
        qCWarning(lcSensorFw) << "the sensor hub was reset, reason" << ev.v[0];
        for (auto it = m_libraries.cbegin(); it != m_libraries.cend(); ++it)
            ssp_lib_add(it.key(), it->hasProfile ? &it->profile : nullptr);
        QProcess::startDetached("systemctl", { "--no-block", "restart", "fresh-sensors-calibration.service" });
        return;
    }
    if (!m_libraries.contains(ev.lib))
        return;
    if (ev.kind == SSP_EV_WRIST_UP)
        holdWakeLock();
    m_libraries.value(ev.lib).listener->message(ev);
}
