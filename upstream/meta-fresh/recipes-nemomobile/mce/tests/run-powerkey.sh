#!/bin/sh
# run-powerkey.sh <mce> <mce-dev>: runs powerkey-test.c with mce's sources at the
# SRCREV of the recipe and meta-asteroid's patches. Needs a C compiler, patch, glib
# and libdbus.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mce=$(cd "$1" && pwd)
dev=$(cd "$2" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cp -r "$mce" "$tmp/mce"
for p in "$here"/../mce/*powerkey*.patch; do
    patch -s -p1 -d "$tmp/mce" < "$p"
done
mkdir "$tmp/mce/libngf"
cat > "$tmp/mce/libngf/ngf.h" <<'END'
typedef struct NgfClient NgfClient;
typedef struct NgfProplist NgfProplist;
typedef enum { NGF_TRANSPORT_DBUS } NgfTransport;
typedef enum { NGF_EVENT_FAILED, NGF_EVENT_COMPLETED, NGF_EVENT_PLAYING, NGF_EVENT_PAUSED } NgfEventState;
typedef void (*NgfCallback)(NgfClient *, uint32_t, NgfEventState, void *);
NgfClient *ngf_client_create(NgfTransport, ...);
void ngf_client_destroy(NgfClient *);
void ngf_client_set_callback(NgfClient *, NgfCallback, void *);
uint32_t ngf_client_play_event(NgfClient *, const char *, NgfProplist *);
END
cd "$tmp/mce"
cflags=$(pkg-config --cflags --libs glib-2.0 gmodule-2.0 dbus-1)
# shellcheck disable=SC2086
cc -std=gnu11 -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -g -D_GNU_SOURCE -DOSSOLOG_COMPILE -I. -I"$dev/include" -DMCE_CONF_DIR="\"$here/../mce\"" -DMCE_VAR_DIR=/var/lib/mce ${CFLAGS:-} \
    -o "$tmp/test" "$here/powerkey-test.c" datapipe.c mce-conf.c mce-lib.c mce-log.c $cflags
"$tmp/test"
