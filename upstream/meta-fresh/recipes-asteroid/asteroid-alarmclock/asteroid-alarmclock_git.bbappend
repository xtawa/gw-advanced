FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI:append:fresh = " file://0001-The-alarm-goes-on-until-it-is-answered.patch"

PR:append:fresh = ".fresh1"

# The event of its sound
RDEPENDS:${PN}:append:fresh = " ngfd"
