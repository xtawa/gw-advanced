SUMMARY = "Sensors of the Galaxy Watch4: sensorfw adaptors, test tool, calibration"
DESCRIPTION = "Talks to Samsung's sensor hub driver (IIO devices and /dev/ssp_sensorhub) \
directly, without the vendor's sensors HAL."
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"
PACKAGE_ARCH = "${MACHINE_ARCH}"

SRC_URI = "file://ssphub.c file://ssphub.h file://fresh-sensors.c file://plugin \
           file://sensorfw-fresh.conf file://sensorfwd-fresh.conf \
           file://fresh-sensors-calibration.sh file://fresh-sensors-calibration.service"
S = "${UNPACKDIR}"

inherit qt6-qmake systemd

DEPENDS = "qtbase sensorfw"
RDEPENDS:${PN} = "sensorfw util-linux-mount"

QMAKE_PROFILES = "${S}/plugin/sspsensors.pro"

do_compile:append() {
    ${CC} ${CFLAGS} -Wall -Wextra ${LDFLAGS} -o fresh-sensors ${S}/fresh-sensors.c ${S}/ssphub.c
}

do_install:append() {
    install -D -m 0755 fresh-sensors ${D}${sbindir}/fresh-sensors
    install -D -m 0755 ${S}/fresh-sensors-calibration.sh ${D}${libexecdir}/fresh-sensors-calibration.sh
    install -D -m 0644 ${S}/fresh-sensors-calibration.service ${D}${systemd_system_unitdir}/fresh-sensors-calibration.service
    install -D -m 0644 ${S}/sensorfwd-fresh.conf ${D}${systemd_system_unitdir}/sensorfwd.service.d/fresh.conf
    install -D -m 0644 ${S}/sensorfw-fresh.conf ${D}${sysconfdir}/sensorfw/fresh.conf
    # sensorfwd looks here
    if [ ! -e ${D}/usr/lib/sensord-qt6/libsspsensorsadaptor-qt6.so ]; then
        bbfatal "the plugin is not where sensorfwd loads it from"
    fi
    # The driver opens /efs/FactoryApp by name
    install -d ${D}/efs
}

SYSTEMD_SERVICE:${PN} = "fresh-sensors-calibration.service"
FILES:${PN} += "/usr/lib/sensord-qt6 ${systemd_system_unitdir}/sensorfwd.service.d /efs"
# A plugin, not a library to link with
FILES_SOLIBSDEV = ""
