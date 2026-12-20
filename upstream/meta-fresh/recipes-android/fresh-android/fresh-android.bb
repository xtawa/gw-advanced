SUMMARY = "Android container from the watch's own partitions"
DESCRIPTION = "Runs One UI 6's init, service managers and HALs in LXC. Nothing \
of Samsung's is in the image: the system, the vendor, the init scripts, the \
APEXes and the SELinux policy are read from the partitions at run time."
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"
PACKAGE_ARCH = "${MACHINE_ARCH}"

SRC_URI = "file://sepolicy-permissive.c file://init.rc file://cgroups.json file://apex-info-list.xml \
           file://lxc.config file://android-start.sh file://android-ready.sh \
           file://fresh-android.service file://fresh-android-ready.service file://70-fresh.rules \
           file://gbinder-fresh.conf"
S = "${UNPACKDIR}"

inherit systemd

RDEPENDS:${PN} = "lxc unzip util-linux-mount util-linux-umount util-linux-mountpoint coreutils"

do_compile() {
    ${CC} ${CFLAGS} -Wall -Wextra ${LDFLAGS} -o sepolicy-permissive sepolicy-permissive.c
}

do_install() {
    install -D -m 0755 sepolicy-permissive ${D}${bindir}/sepolicy-permissive
    install -d ${D}${datadir}/fresh-android ${D}${libexecdir}/fresh-android ${D}${localstatedir}/lib/fresh-android
    install -m 0644 init.rc cgroups.json apex-info-list.xml ${D}${datadir}/fresh-android/
    install -m 0755 android-start.sh android-ready.sh ${D}${libexecdir}/fresh-android/
    install -D -m 0644 lxc.config ${D}${localstatedir}/lib/lxc/android/config
    install -D -m 0644 fresh-android.service ${D}${systemd_system_unitdir}/fresh-android.service
    install -m 0644 fresh-android-ready.service ${D}${systemd_system_unitdir}/
    install -D -m 0644 70-fresh.rules ${D}${nonarch_base_libdir}/udev/rules.d/70-fresh.rules
    install -D -m 0644 gbinder-fresh.conf ${D}${sysconfdir}/gbinder.d/fresh.conf
}

SYSTEMD_SERVICE:${PN} = "fresh-android.service fresh-android-ready.service"
FILES:${PN} += "${localstatedir}/lib/lxc/android ${localstatedir}/lib/fresh-android ${datadir}/fresh-android \
                ${nonarch_base_libdir}/udev/rules.d"
