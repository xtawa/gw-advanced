#!/usr/bin/env bash
# Reproducible source-only builder for gw_wifi_keepalive.jar (DEX-only jar for app_process).
# Zero binaries are committed to git; compiles GwWifiKeepalive.java -> DEX jar on demand.
#
# Usage:
#   ./build_jar.sh --out /path/to/gw_wifi_keepalive.jar
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_JAR=""

while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT_JAR="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$OUT_JAR" ]; then
    echo "Usage: $0 --out <gw_wifi_keepalive.jar>" >&2
    exit 2
fi

D8_BIN="${D8_BIN:-}"
if [ -z "$D8_BIN" ]; then
    for cand in \
        /opt/android-sdk/build-tools/35.0.0/d8 \
        /opt/android-sdk/build-tools/34.0.0/d8 \
        /opt/android-sdk/build-tools/33.0.2/d8 \
        /opt/android-sdk/cmdline-tools/latest/bin/d8 \
        /home/antigravity/twrp_build/src/prebuilts/sdk/tools/linux/bin/d8 \
        "$(command -v d8 2>/dev/null || true)"; do
        if [ -n "$cand" ] && [ -x "$cand" ]; then
            D8_BIN="$cand"
            break
        fi
    done
fi

ANDROID_JAR="${ANDROID_JAR:-}"
if [ -z "$ANDROID_JAR" ]; then
    for cand in \
        /opt/android-sdk/platforms/android-35/android.jar \
        /opt/android-sdk/platforms/android-34/android.jar \
        /opt/android-sdk/platforms/android-33/android.jar \
        /home/antigravity/twrp_build/src/prebuilts/sdk/29/public/android.jar; do
        if [ -f "$cand" ]; then
            ANDROID_JAR="$cand"
            break
        fi
    done
fi

if [ -z "$D8_BIN" ] || [ -z "$ANDROID_JAR" ]; then
    echo "[ERROR] Missing d8 (${D8_BIN:-unset}) or android.jar (${ANDROID_JAR:-unset})" >&2
    exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/gw_wifi_keepalive.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/classes" "$WORK/dex"
javac --release 8 \
    -classpath "$ANDROID_JAR" \
    -d "$WORK/classes" \
    "$SCRIPT_DIR/GwWifiKeepalive.java"

"$D8_BIN" --min-api 30 --lib "$ANDROID_JAR" --output "$WORK/dex" \
    "$WORK/classes/com/gwadvanced/pw5/"*.class

mkdir -p "$(dirname "$OUT_JAR")"
rm -f "$OUT_JAR"
(cd "$WORK/dex" && zip -q -j "$OUT_JAR" classes.dex)

echo "[PASS] Built DEX jar: $OUT_JAR ($(stat -c '%s' "$OUT_JAR") B, sha256=$(sha256sum "$OUT_JAR" | awk '{print $1}'))"
