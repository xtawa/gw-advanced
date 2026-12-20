FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://fresh.conf"

# The HAL runs in the Android container.
do_install:append() {
    install -D -m 0644 ${UNPACKDIR}/fresh.conf ${D}${systemd_system_unitdir}/bluebinder.service.d/fresh.conf
}

FILES:${PN} += "${systemd_system_unitdir}/bluebinder.service.d"
