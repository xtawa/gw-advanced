FILESEXTRAPATHS:prepend:fresh := "${THISDIR}/qtsensors:"
SRC_URI:append:fresh = " file://0005-QHrmSensor-its-private-is-one-of-QSensor.patch"
PR:append:fresh = ".fresh1"
