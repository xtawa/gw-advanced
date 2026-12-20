#!/bin/sh
# run.sh <mce> <mce-dev>: runs battery-udev-test.c with mce's sources at the SRCREV
# of the recipe. Needs a C compiler, patch, glib, libdbus, and libudev's header.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mce=$(cd "$1" && pwd)
dev=$(cd "$2" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$mce" "$tmp/mce"
for p in "$here"/../mce/*battery-udev*.patch; do
    patch -s -p1 -d "$tmp/mce" < "$p"
done
cd "$tmp/mce"
cflags=$(pkg-config --cflags --libs glib-2.0 gmodule-2.0 dbus-1)
# shellcheck disable=SC2086
cc -std=gnu11 -Wall -Wno-unused-function -g -D_GNU_SOURCE -DOSSOLOG_COMPILE -I. -I"$dev/include" -DMCE_CONF_DIR="\"$here/../mce\"" ${CFLAGS:-} \
    -o "$tmp/test" "$here/battery-udev-test.c" datapipe.c mce-conf.c mce-lib.c mce-log.c $cflags
TMPDIR=$tmp "$tmp/test"
