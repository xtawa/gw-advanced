# Sounds with the volumes of their own that PulseAudio keeps for their roles
FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI:append:fresh = " file://alarm_tone.ini file://volume_media.ini file://volume_assistant.ini"

PR:append:fresh = ".fresh1"

do_install:append:fresh() {
    install -m 0644 ${UNPACKDIR}/alarm_tone.ini ${UNPACKDIR}/volume_media.ini ${UNPACKDIR}/volume_assistant.ini ${D}/usr/share/ngfd/events.d/
    sed -i 's/^\(sound.stream.media.role = \)x-maemo$/\1x-notification/' ${D}/usr/share/ngfd/events.d/notification.ini
    grep -q 'role = x-notification' ${D}/usr/share/ngfd/events.d/notification.ini
}
