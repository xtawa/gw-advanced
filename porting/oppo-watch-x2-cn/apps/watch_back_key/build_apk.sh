#!/usr/bin/env bash
# Reproducible source-only builder for WatchBackKey.apk ("返回" lower-key app).
# Zero binaries are committed to git; generates crisp round icon + compiles
# Java/DEX + aligns + signs v1/v2/v3 APK on demand.
#
# Usage:
#   ./build_apk.sh --out /path/to/WatchBackKey.apk [--keystore /path/to/watchback.jks]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_APK=""
KEYSTORE=""

while [ $# -gt 0 ]; do
    case "$1" in
        --out)      OUT_APK="$2"; shift 2 ;;
        --keystore) KEYSTORE="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$OUT_APK" ]; then
    echo "Usage: $0 --out <WatchBackKey.apk> [--keystore <keystore.jks>]" >&2
    exit 2
fi

SDK_BT=""
for cand in \
    /opt/android-sdk/build-tools/35.0.0 \
    /opt/android-sdk/build-tools/34.0.0 \
    /opt/android-sdk/build-tools/33.0.2; do
    if [ -x "$cand/aapt2" ] && [ -x "$cand/apksigner" ] && [ -x "$cand/zipalign" ]; then
        SDK_BT="$cand"
        break
    fi
done
if [ -z "$SDK_BT" ]; then
    echo "[ERROR] Missing Android SDK build-tools (aapt2/zipalign/apksigner)" >&2
    exit 1
fi

D8_BIN=""
for cand in \
    /opt/android-sdk/cmdline-tools/latest/bin/d8 \
    "$SDK_BT/d8" \
    /home/antigravity/twrp_build/src/prebuilts/sdk/tools/linux/bin/d8; do
    if [ -x "$cand" ]; then
        D8_BIN="$cand"
        break
    fi
done

ANDROID_JAR=""
for cand in \
    /opt/android-sdk/platforms/android-34/android.jar \
    /opt/android-sdk/platforms/android-35/android.jar \
    /home/antigravity/twrp_build/src/prebuilts/sdk/29/public/android.jar; do
    if [ -f "$cand" ]; then
        ANDROID_JAR="$cand"
        break
    fi
done
if [ -z "$ANDROID_JAR" ] || [ -z "$D8_BIN" ]; then
    echo "[ERROR] Missing android.jar or d8" >&2
    exit 1
fi

WORK="$(mktemp -d /tmp/watchback_build.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/res/mipmap-xxxhdpi" "$WORK/compiled" "$WORK/gen" "$WORK/classes" "$WORK/dex"
cp -r "$SCRIPT_DIR/res/"* "$WORK/res/"

# Generate crisp 192x192 circular launcher icon (dark slate ring + white back arrow)
python3 - "$WORK/res/mipmap-xxxhdpi/ic_launcher.png" <<'PY'
import math, struct, sys, zlib

W = H = 192
cx = cy = W / 2.0
raw = bytearray()

def dist_seg(px, py, ax, ay, bx, by):
    vx, vy = bx - ax, by - ay
    wx, wy = px - ax, py - ay
    c1 = vx * wx + vy * wy
    if c1 <= 0:
        return math.hypot(px - ax, py - ay)
    c2 = vx * vx + vy * vy
    if c2 <= c1:
        return math.hypot(px - bx, py - by)
    t = c1 / c2
    return math.hypot(px - (ax + t * vx), py - (ay + t * vy))

for y in range(H):
    raw.append(0)
    for x in range(W):
        px, py = x + 0.5, y + 0.5
        r = math.hypot(px - cx, py - cy)
        if r > 94.0:
            raw.extend((0, 0, 0, 0))
            continue
        # Outer anti-aliased circle edge
        alpha = max(0.0, min(1.0, 94.0 - r))
        # Background gradient (deep ocean slate)
        t = y / float(H)
        bg_r = int(28 + 14 * (1.0 - t))
        bg_g = int(42 + 24 * (1.0 - t))
        bg_b = int(68 + 38 * (1.0 - t))
        # Subtle inner cyan accent ring
        ring = max(0.0, 1.0 - abs(r - 86.0) / 3.0)
        br = int(bg_r * (1 - 0.35 * ring) + 56 * 0.35 * ring)
        bg = int(bg_g * (1 - 0.35 * ring) + 189 * 0.35 * ring)
        bb = int(bg_b * (1 - 0.35 * ring) + 248 * 0.35 * ring)

        # Crisp white curved-style back arrow:
        # horizontal shaft (58, 96) -> (134, 96) + upper chevron (58,96)->(94,60) + lower chevron (58,96)->(94,132)
        d = min(
            dist_seg(px, py, 60.0, 96.0, 134.0, 96.0),
            dist_seg(px, py, 58.0, 96.0, 94.0, 60.0),
            dist_seg(px, py, 58.0, 96.0, 94.0, 132.0),
        )
        stroke = max(0.0, min(1.0, (8.5 - d) / 1.6))
        cr = int(br * (1.0 - stroke) + 255 * stroke)
        cg = int(bg * (1.0 - stroke) + 255 * stroke)
        cb = int(bb * (1.0 - stroke) + 255 * stroke)
        ca = int(round(alpha * 255))
        raw.extend((cr, cg, cb, ca))

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
with open(sys.argv[1], "wb") as fp:
    fp.write(png)
PY

"$SDK_BT/aapt2" compile --dir "$WORK/res" -o "$WORK/compiled/res.zip"
"$SDK_BT/aapt2" link \
    -o "$WORK/unsigned.apk" \
    -I "$ANDROID_JAR" \
    --manifest "$SCRIPT_DIR/AndroidManifest.xml" \
    --java "$WORK/gen" \
    "$WORK/compiled/res.zip"

javac --release 8 \
    -classpath "$ANDROID_JAR" \
    -d "$WORK/classes" \
    "$SCRIPT_DIR/src/com/gwadvanced/watchback/"*.java \
    "$WORK/gen/com/gwadvanced/watchback/R.java"

"$D8_BIN" --min-api 26 --lib "$ANDROID_JAR" --output "$WORK/dex" \
    "$WORK/classes/com/gwadvanced/watchback/"*.class

(cd "$WORK/dex" && zip -q -j "$WORK/unsigned.apk" classes.dex)
"$SDK_BT/zipalign" -f -p 4 "$WORK/unsigned.apk" "$WORK/aligned.apk"

if [ -z "$KEYSTORE" ]; then
    KEYSTORE="$WORK/watchback.jks"
fi
if [ ! -f "$KEYSTORE" ]; then
    mkdir -p "$(dirname "$KEYSTORE")"
    keytool -genkeypair -noprompt \
        -keystore "$KEYSTORE" \
        -alias watchback \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -storepass watchback -keypass watchback \
        -dname "CN=WatchBackKey, O=GWAdvanced, C=CN" >/dev/null 2>&1
fi

mkdir -p "$(dirname "$OUT_APK")"
"$SDK_BT/apksigner" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias watchback \
    --ks-pass pass:watchback \
    --key-pass pass:watchback \
    --v1-signing-enabled true \
    --v2-signing-enabled true \
    --out "$OUT_APK" \
    "$WORK/aligned.apk"

"$SDK_BT/apksigner" verify --verbose "$OUT_APK" >/dev/null
echo "[PASS] Built & verified signed APK: $OUT_APK ($(stat -c '%s' "$OUT_APK") B, sha256=$(sha256sum "$OUT_APK" | awk '{print $1}'))"
