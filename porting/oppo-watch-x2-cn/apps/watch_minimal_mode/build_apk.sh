#!/usr/bin/env bash
# Pure-source reproducible builder for WatchMinimalMode.apk ("极简时钟" ultra-low-power Wear app).
# Zero prebuilt binary blobs committed to git; compiles directly with Android SDK
# build-tools (aapt2 + d8 + zipalign + apksigner) + android.jar + javac.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_APK=""
KEYSTORE=""
SDK_ROOT="${ANDROID_SDK_ROOT:-/opt/android-sdk}"

while [ $# -gt 0 ]; do
    case "$1" in
        --out)      OUT_APK="$2"; shift 2 ;;
        --keystore) KEYSTORE="$2"; shift 2 ;;
        --sdk)      SDK_ROOT="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[ -n "$OUT_APK" ] || { echo "Usage: $0 --out <WatchMinimalMode.apk> [--keystore <path.jks>] [--sdk <android-sdk>]" >&2; exit 2; }

BT_DIR="$(ls -d "$SDK_ROOT"/build-tools/* 2>/dev/null | sort -V | tail -n1 || true)"
PLAT_JAR="$(ls "$SDK_ROOT"/platforms/android-30/android.jar "$SDK_ROOT"/platforms/android-*/android.jar 2>/dev/null | head -n1 || true)"
if [ -z "$BT_DIR" ] || [ ! -x "$BT_DIR/aapt2" ] || [ ! -x "$BT_DIR/d8" ] || [ ! -x "$BT_DIR/apksigner" ] || [ ! -f "$PLAT_JAR" ]; then
    echo "[ERROR] Android SDK build-tools / android.jar not found under $SDK_ROOT" >&2
    exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/res/mipmap-xhdpi" "$WORK/res/values" "$WORK/gen" "$WORK/classes" "$WORK/dex"
cp -f "$SCRIPT_DIR/res/values/strings.xml" "$WORK/res/values/"
cp -f "$SCRIPT_DIR/res/values/styles.xml" "$WORK/res/values/"

# Procedurally generate a crisp 192x192 pure-black OLED circular minimalist clock icon PNG (zero repo blobs)
python3 - "$WORK/res/mipmap-xhdpi/ic_launcher.png" <<'PY'
import math, struct, sys, zlib

out_path = sys.argv[1]
W = H = 192
cx = cy = (W - 1) / 2.0
raw = bytearray()

def dist_segment(px, py, x1, y1, x2, y2):
    vx, vy = x2 - x1, y2 - y1
    wx, wy = px - x1, py - y1
    c1 = vx * wx + vy * wy
    if c1 <= 0.0:
        return math.hypot(px - x1, py - y1)
    c2 = vx * vx + vy * vy
    if c2 <= c1:
        return math.hypot(px - x2, py - y2)
    b = c1 / c2
    return math.hypot(px - (x1 + b * vx), py - (y1 + b * vy))

# Hour hand (10 o'clock) & minute hand (2 o'clock)
hx, hy = cx - 34.0, cy - 20.0
mx, my = cx + 44.0, cy - 26.0

for y in range(H):
    raw.append(0)
    for x in range(W):
        dx = x - cx
        dy = y - cy
        r = math.hypot(dx, dy)
        if r > 91.0:
            raw.extend((0, 0, 0, 0))
            continue

        # Pure OLED black circular face
        pr, pg, pb, pa = 6, 8, 12, 255

        # Subtle emerald power-saving outer bezel ring
        if 83.0 <= r <= 89.0:
            pr, pg, pb = 52, 211, 153

        # 4 minimal cardinal tick marks (12, 3, 6, 9)
        if 68.0 <= r <= 77.0 and (abs(dx) <= 2.4 or abs(dy) <= 2.4):
            pr, pg, pb = 148, 163, 184

        # Minimalist clock hands (soft ice-grey)
        if dist_segment(x, y, cx, cy, hx, hy) <= 4.2 or dist_segment(x, y, cx, cy, mx, my) <= 3.2:
            pr, pg, pb = 216, 226, 236

        # Emerald center pivot dot
        if r <= 6.5:
            pr, pg, pb = 52, 211, 153

        if r > 89.0:
            pa = max(0, min(255, int((91.0 - r) * 127.5)))
        raw.extend((pr, pg, pb, pa))

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
with open(out_path, "wb") as fp:
    fp.write(png)
PY

# 1. Compile & link resources with aapt2
"$BT_DIR/aapt2" compile --dir "$WORK/res" -o "$WORK/res.zip"
"$BT_DIR/aapt2" link \
    -o "$WORK/unsigned.apk" \
    -I "$PLAT_JAR" \
    --manifest "$SCRIPT_DIR/AndroidManifest.xml" \
    --java "$WORK/gen" \
    --min-sdk-version 26 \
    --target-sdk-version 30 \
    --auto-add-overlay \
    "$WORK/res.zip"

# 2. Compile Java 8 sources -> classes.dex
javac --release 8 \
    -classpath "$PLAT_JAR" \
    -d "$WORK/classes" \
    "$WORK/gen/com/gwadvanced/minimalmode/R.java" \
    "$SCRIPT_DIR/src/com/gwadvanced/minimalmode/PowerStateController.java" \
    "$SCRIPT_DIR/src/com/gwadvanced/minimalmode/MinimalClockActivity.java"

"$BT_DIR/d8" --min-api 26 --lib "$PLAT_JAR" --output "$WORK/dex" \
    $(find "$WORK/classes" -name '*.class')

# 3. Pack classes.dex, zipalign, and sign (v1+v2+v3)
(cd "$WORK/dex" && zip -q -u "$WORK/unsigned.apk" classes.dex)
"$BT_DIR/zipalign" -f -p 4 "$WORK/unsigned.apk" "$WORK/aligned.apk"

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
"$BT_DIR/apksigner" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias watchback \
    --ks-pass pass:watchback \
    --key-pass pass:watchback \
    --out "$OUT_APK" \
    "$WORK/aligned.apk"

"$BT_DIR/apksigner" verify "$OUT_APK"
echo "[PASS] Built & verified WatchMinimalMode.apk -> $OUT_APK ($(stat -c%s "$OUT_APK") B)"
