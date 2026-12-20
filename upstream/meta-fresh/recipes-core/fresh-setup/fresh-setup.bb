SUMMARY = "Boot-time setup of the Galaxy Watch4: SSH keys, Wi-Fi, logs on /cache"
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"

SRC_URI = "file://fresh-setup.sh file://fresh-setup.service file://fresh-guard.sh file://fresh-guard.service \
           file://fresh-recorder.c file://fresh-recorder.service \
           file://fresh-wifi-suspend.c file://fresh-wifi-suspend.service \
           file://fresh.conf file://sshd-fresh.conf file://journald-fresh.conf file://connman-main.conf"
S = "${UNPACKDIR}"

inherit systemd pkgconfig

DEPENDS = "systemd"

RDEPENDS:${PN} = "fresh-ssh openssh-sshd openssh-keygen kmod iproute2 coreutils"

do_compile() {
    ${CC} ${CFLAGS} -Wall -Wextra ${LDFLAGS} -o fresh-recorder fresh-recorder.c
    ${CC} ${CFLAGS} -Wall -Wextra ${LDFLAGS} -o fresh-wifi-suspend fresh-wifi-suspend.c $(pkg-config --cflags --libs libsystemd)
}

do_install() {
    install -d ${D}${libexecdir}
    install -m 0755 fresh-setup.sh fresh-guard.sh fresh-recorder fresh-wifi-suspend ${D}${libexecdir}/
    install -D -m 0644 fresh-setup.service ${D}${systemd_system_unitdir}/fresh-setup.service
    install -m 0644 fresh-guard.service fresh-recorder.service fresh-wifi-suspend.service ${D}${systemd_system_unitdir}/
    install -D -m 0644 fresh.conf ${D}${sysconfdir}/systemd/system.conf.d/fresh.conf
    install -D -m 0644 journald-fresh.conf ${D}${sysconfdir}/systemd/journald.conf.d/fresh.conf
    install -D -m 0644 sshd-fresh.conf ${D}${sysconfdir}/ssh/sshd_config.d/10-fresh.conf
    install -D -m 0644 connman-main.conf ${D}${sysconfdir}/connman/main.conf
    # connman does the networking, and there is no USB connector. Conditions, not
    # masks: the packages' own scripts enable the units at image creation.
    for u in systemd-networkd.service systemd-networkd.socket systemd-networkd-wait-online.service \
        usb-moded.service systemd-journald-audit.socket; do
        install -d ${D}${sysconfdir}/systemd/system/$u.d
        printf '[Unit]\nConditionPathExists=/run/fresh/unused-unit\n' > ${D}${sysconfdir}/systemd/system/$u.d/fresh.conf
    done
}

SYSTEMD_SERVICE:${PN} = "fresh-setup.service fresh-guard.service fresh-recorder.service fresh-wifi-suspend.service"
FILES:${PN} += "${sysconfdir}"
