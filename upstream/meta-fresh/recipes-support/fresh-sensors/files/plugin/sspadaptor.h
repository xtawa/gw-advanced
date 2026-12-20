// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SSPADAPTOR_H
#define SSPADAPTOR_H

#include <QDBusArgument>
#include <datatypes/heartratedata.h>
#include <datatypes/orientationdata.h>
#include <datatypes/timedunsigned.h>
#include <deviceadaptor.h>
#include <deviceadaptorringbuffer.h>

#include "ssphubclient.h"

/* One sensor of the hub. Off unless somebody listens, and off with the display
 * unless the listener asked for a standby override (QSensor::alwaysOn). The
 * step counter and the wrist are for when the display is off. */
class SspAdaptor : public DeviceAdaptor, public SspListener
{
    Q_OBJECT

public:
    static DeviceAdaptor *factoryMethod(const QString &id) { return new SspAdaptor(id); }

    void init() override {}
    bool startAdaptor() override { return isValid(); }
    void stopAdaptor() override;
    bool startSensor() override;
    void stopSensor() override;
    bool standby() override;
    bool resume() override;

    void displayChanged(bool on) override;
    void sample(const ssp_sample &s) override;
    void message(const ssp_event &ev) override;

protected:
    SspAdaptor(const QString &id);
    ~SspAdaptor();

    unsigned int interval() const override { return m_interval; }
    bool setInterval(const int sessionId, const unsigned int interval_us) override;

private:
    void evaluate();
    void loadSteps();
    void saveSteps();

    int m_type; /* bypass sensor, or SSP_SCONTEXT */
    int m_lib;
    const char *m_iio;
    unsigned int m_interval; /* us */
    ssp_profile m_profile;
    quint32 m_steps;
    bool m_shouldBeRunning;
    bool m_inStandby;
    bool m_running;

    DeviceAdaptorRingBuffer<TimedXyzData> *m_xyz;
    DeviceAdaptorRingBuffer<TimedUnsigned> *m_unsigned;
    DeviceAdaptorRingBuffer<HeartRateData> *m_heartRate;
};

#endif
