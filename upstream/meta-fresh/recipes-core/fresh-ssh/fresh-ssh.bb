SUMMARY = "SSH for the settings: on and off, password, keys"
DESCRIPTION = "org.asteroidos.Ssh1 on the system bus, for the settings of the watch and \
of the phone: SSH on and off, login with the password of the user, that password, \
and the keys sshd takes."
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"
PACKAGE_ARCH = "${MACHINE_ARCH}"
PR = "r1"

SRC_URI = "file://Makefile file://main.c file://key.c file://key.h file://fresh-ssh.service \
           file://sshd-socket.conf file://org.asteroidos.Ssh1.conf file://org.asteroidos.Ssh1.service"
S = "${UNPACKDIR}"

DEPENDS = "systemd openssl"
RDEPENDS:${PN} = "openssh-sshd shadow"

inherit pkgconfig systemd

do_compile() {
    oe_runmake CC="${CC}" CFLAGS="${CFLAGS}" LDFLAGS="${LDFLAGS}" all
}

do_install() {
    oe_runmake DESTDIR=${D} install
}

# The bus starts it
SYSTEMD_SERVICE:${PN} = "fresh-ssh.service"
SYSTEMD_AUTO_ENABLE = "disable"
FILES:${PN} += "${systemd_system_unitdir} ${datadir}/dbus-1 ${sysconfdir}"

# What sshd reads is there from boot on; after an update it is made again
pkg_postinst:${PN}() {
    if [ -z "$D" ]; then
        ${libexecdir}/fresh-ssh apply || true
    fi
}
