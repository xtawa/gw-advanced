TEMPLATE = lib
CONFIG += plugin c++17 warn_on thread
QT += dbus
QT -= gui

TARGET = sspsensorsadaptor-qt$${QT_MAJOR_VERSION}

HEADERS += sspplugin.h sspadaptor.h ssphubclient.h ../ssphub.h
SOURCES += sspplugin.cpp sspadaptor.cpp ssphubclient.cpp ../ssphub.c

SENSORFW_INCLUDE = $$[QT_SYSROOT]/usr/include/sensord-qt$${QT_MAJOR_VERSION}
INCLUDEPATH += .. $$SENSORFW_INCLUDE $$SENSORFW_INCLUDE/datatypes
LIBS += -lsensorfw-qt$${QT_MAJOR_VERSION} -lsensordatatypes-qt$${QT_MAJOR_VERSION}

target.path = $$[QT_INSTALL_LIBS]/sensord-qt$${QT_MAJOR_VERSION}
INSTALLS += target
