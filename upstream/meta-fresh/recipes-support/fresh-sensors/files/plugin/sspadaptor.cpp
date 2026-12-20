// SPDX-License-Identifier: GPL-2.0-or-later
#include "sspadaptor.h"

#include <QFile>
#include <config.h>
#include <logging.h>

static QString stepsFile()
{
    char p[256];
    return QString::fromLocal8Bit(ssp_path(p, sizeof p, "/run/fresh-sensors.steps"));
}

SspAdaptor::SspAdaptor(const QString &id)
    : DeviceAdaptor(id)
    , m_type(SSP_SCONTEXT)
    , m_lib(0)
    , m_iio("scontext_iio")
    , m_interval(0)
    , m_profile()
    , m_steps(0)
    , m_shouldBeRunning(false)
    , m_inStandby(false)
    , m_running(false)
    , m_xyz(nullptr)
    , m_unsigned(nullptr)
    , m_heartRate(nullptr)
{
    SensorFrameworkConfig *conf = SensorFrameworkConfig::configuration();
    const char *sensor = nullptr;
    unsigned int min_ms = 0, max_ms = 0, default_ms = 0;
    int range = 0;

    if (id.startsWith("accelerometer")) {
        m_type = SSP_ACCEL;
        m_iio = "accelerometer_sensor";
        sensor = "accelerometer";
        min_ms = 10, max_ms = 160, default_ms = 100;
        range = 8000; /* mG */
        m_xyz = new DeviceAdaptorRingBuffer<TimedXyzData>(1);
    } else if (id.startsWith("gyroscope")) {
        m_type = SSP_GYRO;
        m_iio = "gyro_sensor";
        sensor = "gyroscopeadaptor";
        min_ms = 10, max_ms = 160, default_ms = 100;
        range = 2000000; /* mdps */
        m_xyz = new DeviceAdaptorRingBuffer<TimedXyzData>(1);
    } else if (id.startsWith("pressure")) {
        m_type = SSP_PRESSURE;
        m_iio = "pressure_sensor";
        sensor = "pressure";
        min_ms = 100, max_ms = 1000, default_ms = 1000;
        range = 126000; /* Pa */
        m_unsigned = new DeviceAdaptorRingBuffer<TimedUnsigned>(1);
    } else if (id.startsWith("als")) {
        m_type = SSP_LIGHT;
        m_iio = "light_sensor";
        sensor = "als";
        min_ms = 100, max_ms = 1000, default_ms = 200;
        range = 60000; /* lux */
        m_unsigned = new DeviceAdaptorRingBuffer<TimedUnsigned>(1);
    } else if (id.startsWith("hrm")) {
        m_lib = conf->value<int>("heartrate/library", SSP_LIB_HR_BATCH_NW);
        sensor = "hrm";
        min_ms = max_ms = default_ms = 1000;
        range = 255;
        m_heartRate = new DeviceAdaptorRingBuffer<HeartRateData>(1);
    } else if (id.startsWith("stepcounter")) {
        m_lib = SSP_LIB_PEDOMETER;
        sensor = "stepcounter";
        range = 1;
        m_profile.height_cm = conf->value<int>("stepcounter/height", 170);
        m_profile.weight_kg = conf->value<int>("stepcounter/weight", 65);
        m_profile.gender = conf->value<int>("stepcounter/gender", 1);
        m_unsigned = new DeviceAdaptorRingBuffer<TimedUnsigned>(1);
        loadSteps();
    } else if (id.startsWith("wristgesture")) {
        m_lib = SSP_LIB_WRIST_UP;
        sensor = "wristgesture";
        range = 1;
        m_unsigned = new DeviceAdaptorRingBuffer<TimedUnsigned>(1);
    }

    if (m_xyz)
        setAdaptedSensor(sensor, m_iio, m_xyz);
    else if (m_unsigned)
        setAdaptedSensor(sensor, m_iio, m_unsigned);
    else if (m_heartRate)
        setAdaptedSensor(sensor, m_iio, m_heartRate);
    else
        qFatal("no such sensor: %s", qPrintable(id));

    int found = ssp_iio_find(m_iio);
    if (found < 0) {
        qCWarning(lcSensorFw) << id << m_iio << "not found";
        setValid(false);
    }
    setDescription(QString("Samsung sensor hub, %1").arg(m_iio));
    m_interval = default_ms * 1000;
    introduceAvailableDataRange(DataRange(m_xyz ? -range : 0, range, 1));
    introduceAvailableInterval(DataRange(min_ms * 1000, max_ms * 1000, 0));
    setDefaultInterval(m_interval);
    SspHubClient::instance()->attach(this);
}

SspAdaptor::~SspAdaptor()
{
    SspHubClient::instance()->detach(this);
    stopSensor();
    delete m_xyz;
    delete m_unsigned;
    delete m_heartRate;
}

void SspAdaptor::evaluate()
{
    bool always = m_lib == SSP_LIB_PEDOMETER || m_lib == SSP_LIB_WRIST_UP;
    bool run = m_shouldBeRunning && (always || deviceStandbyOverride() || !m_inStandby);

    if (run == m_running)
        return;
    SspHubClient *hub = SspHubClient::instance();
    if (run) {
        m_running = m_type == SSP_SCONTEXT ? hub->startLibrary(m_lib, &m_profile, this)
                                           : hub->startSensor(m_type, m_iio, m_interval / 1000, this);
        if (!m_running)
            qCWarning(lcSensorFw) << id() << "did not start";
    } else {
        if (m_type == SSP_SCONTEXT)
            hub->stopLibrary(m_lib);
        else
            hub->stopSensor(m_type);
        m_running = false;
    }
    getAdaptedSensor()->setIsRunning(m_running);
}

void SspAdaptor::stopAdaptor()
{
    stopSensor();
}

bool SspAdaptor::startSensor()
{
    m_shouldBeRunning = true;
    evaluate();
    return m_running;
}

void SspAdaptor::stopSensor()
{
    m_shouldBeRunning = false;
    evaluate();
}

bool SspAdaptor::standby()
{
    m_inStandby = true;
    evaluate();
    return true;
}

bool SspAdaptor::resume()
{
    m_inStandby = false;
    evaluate();
    return true;
}

void SspAdaptor::displayChanged(bool on)
{
    setScreenBlanked(!on);
    if (on)
        resume();
    else
        standby();
}

bool SspAdaptor::setInterval(const int, const unsigned int interval_us)
{
    m_interval = interval_us;
    if (m_type == SSP_SCONTEXT) /* the library's own */
        return true;
    return SspHubClient::instance()->setPeriod(m_type, qMax(1u, m_interval / 1000));
}

void SspAdaptor::sample(const ssp_sample &s)
{
    quint64 timestamp = s.timestamp / 1000;

    if (m_xyz) {
        const double scale = m_type == SSP_ACCEL ? SSP_ACCEL_G * 1000 : SSP_GYRO_DPS * 1000;
        TimedXyzData *d = m_xyz->nextSlot();
        d->timestamp_ = timestamp;
        d->x_ = s.v[0] * scale;
        d->y_ = s.v[1] * scale;
        d->z_ = s.v[2] * scale;
        m_xyz->commit();
        m_xyz->wakeUpReaders();
    } else if (m_unsigned) {
        TimedUnsigned *d = m_unsigned->nextSlot();
        d->timestamp_ = timestamp;
        d->value_ = m_type == SSP_PRESSURE ? s.v[0] * SSP_PRESSURE_HPA * 100 : s.v[0];
        m_unsigned->commit();
        m_unsigned->wakeUpReaders();
    }
}

void SspAdaptor::message(const ssp_event &ev)
{
    quint64 timestamp = ev.timestamp / 1000;

    if (m_heartRate && ev.kind == SSP_EV_HEARTRATE) {
        static const HrmStatus status[] = { HrmUnreliable, HrmAccuracyLow, HrmAccuracyMedium, HrmAccuracyHigh };
        HeartRateData *d = m_heartRate->nextSlot();
        d->timestamp_ = timestamp;
        d->bpm_ = ev.v[0];
        d->status_ = ev.v[1] < 0 || ev.v[1] > 3 ? HrmNoContact : status[ev.v[1]];
        m_heartRate->commit();
        m_heartRate->wakeUpReaders();
    } else if (m_unsigned && (ev.kind == SSP_EV_STEPS || ev.kind == SSP_EV_WRIST_UP)) {
        if (ev.kind == SSP_EV_STEPS) {
            m_steps += ev.v[0];
            saveSteps();
        }
        TimedUnsigned *d = m_unsigned->nextSlot();
        d->timestamp_ = timestamp;
        d->value_ = m_steps; /* 0 for the wrist: mce's "tilted" */
        m_unsigned->commit();
        m_unsigned->wakeUpReaders();
    }
}

/* The hub reports increments, sensorfw's clients expect the steps since boot. */
void SspAdaptor::loadSteps()
{
    QFile f(stepsFile());
    if (f.open(QIODevice::ReadOnly))
        m_steps = f.readAll().trimmed().toUInt();
}

void SspAdaptor::saveSteps()
{
    QFile f(stepsFile());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QByteArray::number(m_steps));
}
