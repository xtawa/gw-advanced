// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SSPPLUGIN_H
#define SSPPLUGIN_H

#include <plugin.h>

class SspPlugin : public Plugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "com.nokia.SensorService.Plugin/1.0")

private:
    void Register(class Loader &l) override;
};

#endif
