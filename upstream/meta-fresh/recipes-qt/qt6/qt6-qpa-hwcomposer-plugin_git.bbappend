FILESEXTRAPATHS:prepend:fresh := "${THISDIR}/qt6-qpa-hwcomposer-plugin:"
SRC_URI:append:fresh = " file://0001-v20-update-in-doze-instead-of-on.patch;striplevel=2 \
                        file://0002-v20-let-the-launcher-end-an-ambient-update.patch;striplevel=2"
