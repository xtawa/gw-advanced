SUMMARY = "GNSS positions on D-Bus from the vendor's HAL"
DESCRIPTION = "Client of Samsung's android.hardware.gnss@2.1 HAL in the Android \
container: position, speed, altitude, satellites and NMEA on the system bus, \
power for the receiver only while somebody listens; gnss-test to try it."
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"
PACKAGE_ARCH = "${MACHINE_ARCH}"

SRC_URI = "file://Makefile file://fresh-gnss.c file://fresh-gnss-off.c file://gnss-test.c \
           file://gnss-aid.c file://gnss-aid.h file://gnss-fsm.c file://gnss-fsm.h \
           file://gnss-hal.c file://gnss-hal.h file://gnss-types.h file://nmea.c file://nmea.h \
           file://android.sh file://fresh-gnss.service file://org.fresh.Gnss.conf file://org.fresh.Gnss.service"
S = "${UNPACKDIR}"

DEPENDS = "glib-2.0 libgbinder libglibutil"
RDEPENDS:${PN} = "fresh-android lxc"

inherit pkgconfig systemd

do_compile() {
    oe_runmake CC="${CC}" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" all
}

do_install() {
    install -D -m 0755 fresh-gnss ${D}${libexecdir}/fresh-gnss/fresh-gnss
    install -m 0755 fresh-gnss-off ${D}${libexecdir}/fresh-gnss/off
    install -m 0755 android.sh ${D}${libexecdir}/fresh-gnss/android
    install -D -m 0755 gnss-test ${D}${bindir}/gnss-test
    install -D -m 0644 fresh-gnss.service ${D}${systemd_system_unitdir}/fresh-gnss.service
    install -D -m 0644 org.fresh.Gnss.conf ${D}${datadir}/dbus-1/system.d/org.fresh.Gnss.conf
    install -D -m 0644 org.fresh.Gnss.service ${D}${datadir}/dbus-1/system-services/org.fresh.Gnss.service
}

# The bus starts it for its first client.
SYSTEMD_SERVICE:${PN} = "fresh-gnss.service"
SYSTEMD_AUTO_ENABLE = "disable"
FILES:${PN} += "${datadir}/dbus-1"
