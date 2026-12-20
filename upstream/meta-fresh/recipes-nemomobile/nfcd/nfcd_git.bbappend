FILESEXTRAPATHS:prepend:fresh := "${THISDIR}/files:"
SRC_URI:append:fresh = " file://fresh.conf"
RDEPENDS:${PN}:append:fresh = " nfcd-binder-plugin"

# The NFC HAL runs in the Android container.
do_install:append:fresh() {
    install -D -m 0644 ${UNPACKDIR}/fresh.conf ${D}${systemd_system_unitdir}/nfcd.service.d/fresh.conf
}

FILES:${PN}:append:fresh = " ${systemd_system_unitdir}/nfcd.service.d"
