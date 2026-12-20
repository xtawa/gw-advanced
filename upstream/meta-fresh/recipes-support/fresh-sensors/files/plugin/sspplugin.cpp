// SPDX-License-Identifier: GPL-2.0-or-later
#include "sspplugin.h"
#include "sspadaptor.h"

#include <logging.h>
#include <sensormanager.h>

void SspPlugin::Register(class Loader &)
{
    SensorManager &sm = SensorManager::instance();

    qCInfo(lcSensorFw) << "registering the sensor hub's adaptors";
    sm.registerDeviceAdaptor<SspAdaptor>("accelerometeradaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("gyroscopeadaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("pressureadaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("alsadaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("hrmadaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("stepcounteradaptor");
    sm.registerDeviceAdaptor<SspAdaptor>("wristgestureadaptor");
}
