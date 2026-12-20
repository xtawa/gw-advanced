SUMMARY = "Vibrator, input devices, swap and scheduler groups of the Galaxy Watch4"
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"
PACKAGE_ARCH = "${MACHINE_ARCH}"

SRC_URI = "file://fresh-vibrator.conf file://fresh-bezel.conf file://60-fresh-hardware.rules \
           file://fresh-zram.sh file://fresh-zram.service file://60-fresh-memory.conf \
           file://fresh-stune.sh file://fresh-stune.service file://pulseaudio-boost.conf \
           file://fresh-firmware.sh file://fresh-pulse-card.sh file://fresh-pulse-card.service"
S = "${UNPACKDIR}"

inherit systemd

RDEPENDS:${PN} = "util-linux-mount util-linux-mountpoint util-linux-mkswap util-linux-swapon util-linux-swapoff \
                   pulseaudio-server"

do_install() {
    install -D -m 0644 fresh-vibrator.conf ${D}${nonarch_libdir}/tmpfiles.d/fresh-vibrator.conf
    install -m 0644 fresh-bezel.conf ${D}${nonarch_libdir}/tmpfiles.d/
    install -D -m 0644 60-fresh-hardware.rules ${D}${nonarch_base_libdir}/udev/rules.d/60-fresh-hardware.rules
    install -D -m 0644 60-fresh-memory.conf ${D}${nonarch_libdir}/sysctl.d/60-fresh-memory.conf
    install -d ${D}${libexecdir} ${D}${systemd_system_unitdir}
    install -m 0755 fresh-zram.sh fresh-stune.sh fresh-firmware.sh fresh-pulse-card.sh ${D}${libexecdir}/
    install -m 0644 fresh-zram.service fresh-stune.service ${D}${systemd_system_unitdir}/
    install -D -m 0644 fresh-pulse-card.service ${D}${systemd_user_unitdir}/fresh-pulse-card.service
    install -D -m 0644 pulseaudio-boost.conf ${D}${systemd_user_unitdir}/pulseaudio.service.d/boost.conf
}

SYSTEMD_SERVICE:${PN} = "fresh-zram.service fresh-stune.service"
FILES:${PN} += "${nonarch_libdir}/tmpfiles.d ${nonarch_libdir}/sysctl.d ${nonarch_base_libdir}/udev/rules.d \
                ${systemd_user_unitdir}"
