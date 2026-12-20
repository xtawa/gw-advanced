FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

# The stock precondition of hybris machines waits for something this container
# never creates.
SRC_URI:append:fresh = " file://asteroid-launcher-precondition-fresh \
                        file://0001-lipstick-don-t-redraw-the-ambient-screen-on-every-resume.patch \
                        file://0002-compositor-a-back-button.patch \
                        file://0003-lipstick-hand-the-ambient-screen-over-to-the-display.patch \
                        file://0004-compositor-the-power-button-goes-to-the-watchface.patch \
                        file://0005-lipstick-keep-the-language-for-the-next-session.patch \
                        file://0006-compositor-an-app-stays-when-the-display-comes-back-at-once.patch \
                        file://0007-Separate-volumes.patch"

PR:append:fresh = ".fresh6"

inherit volume-texts

do_install:append:fresh() {
    install -m 0755 ${UNPACKDIR}/asteroid-launcher-precondition-fresh ${D}/usr/bin/asteroid-launcher-precondition

    # The launcher makes its own store: an empty one would replace that of the user
    # with every installation
    rm ${D}/home/ceres/.local/share/system/privileged/Notifications/notifications.db*
}

# The store was in the package once, and opkg removes what the version before had and
# this one has not: hard links keep it meanwhile, also for a launcher that runs. As ceres,
# because the directory belongs to it.
pkg_preinst:${PN}:append:fresh() {
    if [ -z "$D" ] && grep -q /Notifications/notifications.db ${localstatedir}/lib/opkg/info/${PN}.list 2>/dev/null; then
        su -s /bin/sh -c '
            cd /home/ceres/.local/share/system/privileged/Notifications 2>/dev/null && [ -f notifications.db ] || exit 0
            # An update before this one was cut short
            [ -f .update/notifications.db ] && [ ! .update/notifications.db -ef notifications.db ] && exit 0
            rm -rf .update && mkdir .update && ln notifications.db .update/ || exit 1
            for f in notifications.db-wal notifications.db-shm; do
                [ ! -f $f ] || ln $f .update/ || { rm -rf .update; exit 1; }
            done' ceres || exit 1
    fi
}

pkg_postinst:${PN}:prepend:fresh() {
    if [ -z "$D" ]; then
        su -s /bin/sh -c '
            cd /home/ceres/.local/share/system/privileged/Notifications 2>/dev/null && [ -f .update/notifications.db ] || exit 0
            if [ ! -e notifications.db ]; then
                rm -f notifications.db-wal notifications.db-shm
                for f in notifications.db-shm notifications.db-wal notifications.db; do
                    [ ! -f .update/$f ] || ln .update/$f . || exit 1
                done
            fi
            # Another one, of a launcher that was started meanwhile: the next start puts
            # ours in its place
            [ -f .update/notifications.db ] && [ ! .update/notifications.db -ef notifications.db ] || rm -rf .update' ceres || true
    fi
}
