FILESEXTRAPATHS:prepend:fresh := "${THISDIR}/sensorfw:"
SRC_URI:append:fresh = " file://0001-hrmsensor-send-every-reading.patch"

PR:append:fresh = ".fresh1"
