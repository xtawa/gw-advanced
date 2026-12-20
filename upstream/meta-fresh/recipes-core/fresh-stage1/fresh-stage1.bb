SUMMARY = "/system/bin/init of the DSU slot: from Android's first-stage init to systemd"
LICENSE = "GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-or-later;md5=fed54355545ffd980b814dab4a3b312c"
COMPATIBLE_MACHINE = "fresh"

SRC_URI = "file://stage1.c"
S = "${UNPACKDIR}"

do_compile() {
    ${CC} ${CFLAGS} -Wall -Wextra ${LDFLAGS} -static -o init stage1.c
}

# The directories are the ones first-stage init moves its mounts to; init.rc
# is there because magiskinit patches one.
do_install() {
    install -D -m 0755 init ${D}/system/bin/init
    install -d ${D}/system/etc/init/hw
    echo "# not Android" > ${D}/system/etc/init/hw/init.rc
    for d in metadata vendor product odm prism optics cache data system_ext debug_ramdisk second_stage_resources apex config; do
        install -d ${D}/$d
    done
}

FILES:${PN} = "/system /metadata /vendor /product /odm /prism /optics /cache /data /system_ext \
               /debug_ramdisk /second_stage_resources /apex /config"
INSANE_SKIP:${PN} = "installed-vs-shipped"
