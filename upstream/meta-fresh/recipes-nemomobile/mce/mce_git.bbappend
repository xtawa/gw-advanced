FILESEXTRAPATHS:prepend:fresh := "${THISDIR}/mce:"
SRC_URI:append:fresh = " file://0001-battery-udev-present-is-no-charger-when-there-is-online.patch \
                        file://0002-battery-udev-a-setting-to-not-guess-that-the-battery.patch \
                        file://60-fresh.ini"
SRC_URI:append:fresh = " file://0003-powerkey-let-the-home-screen-come-before-blanking.patch \
                        file://0004-powerkey-a-palm-is-no-half-of-a-double-press.patch \
                        file://61-powerkey.ini"

PR:append:fresh = ".fresh3"

do_install:append:fresh() {
    install -m 0644 ${UNPACKDIR}/60-fresh.ini ${D}${sysconfdir}/mce/60-fresh.ini
    # Tilt-to-wake turns the display on at every raise of the wrist: a choice of
    # the user, in Settings > Display
    printf '\n/system/osso/dsm/display/wrist_sensor_enabled=false\n' >> ${D}${localstatedir}/lib/mce/builtin-gconf.values
    install -m 0644 ${UNPACKDIR}/61-powerkey.ini ${D}${sysconfdir}/mce/61-powerkey.ini
}
