#!/usr/bin/env bash
# Build the safe read-only MiWearUpdater.apk stub from source using Android SDK build-tools.
#
# Usage:
#   ./build_updater_stub.sh <out_apk> [work_dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <out_apk> [work_dir]" >&2
  exit 2
fi

OUT_APK="$1"
WORK_DIR="${2:-$(mktemp -d)}"
BUILD_TOOLS="${ANDROID_BUILD_TOOLS:-/opt/android-sdk/build-tools/35.0.0}"
ANDROID_JAR="${ANDROID_JAR:-/opt/android-sdk/platforms/android-35/android.jar}"

mkdir -p "$(dirname "$OUT_APK")" "${WORK_DIR}/classes" "${WORK_DIR}/dex"

echo "=== [1/4] Compiling MiWearUpdater stub Java sources ==="
javac --release 11 \
  -cp "$ANDROID_JAR" \
  -d "${WORK_DIR}/classes" \
  "${SCRIPT_DIR}/src/com/android/updater/MainActivity.java" \
  "${SCRIPT_DIR}/src/com/android/updater/UpdateSettingActivity.java"

echo "=== [2/4] Converting to DEX with d8 ==="
"${BUILD_TOOLS}/d8" --min-api 34 --lib "$ANDROID_JAR" \
  --output "${WORK_DIR}/dex" \
  "${WORK_DIR}/classes/com/android/updater/MainActivity.class" \
  "${WORK_DIR}/classes/com/android/updater/UpdateSettingActivity.class"

echo "=== [3/4] Packaging APK with aapt2 + zipalign ==="
"${BUILD_TOOLS}/aapt2" link \
  -I "$ANDROID_JAR" \
  --manifest "${SCRIPT_DIR}/AndroidManifest.xml" \
  -o "${WORK_DIR}/unsigned.apk"

(cd "${WORK_DIR}/dex" && zip -q -0 -u "${WORK_DIR}/unsigned.apk" classes.dex)
"${BUILD_TOOLS}/zipalign" -f -p 4 "${WORK_DIR}/unsigned.apk" "${WORK_DIR}/aligned.apk"

echo "=== [4/4] Signing APK with ephemeral build keystore (v2+v3) ==="
KEYSTORE="${WORK_DIR}/stub-debug.jks"
if [ ! -f "$KEYSTORE" ]; then
  keytool -genkeypair -noprompt \
    -keystore "$KEYSTORE" \
    -storepass android -keypass android \
    -alias miwear_updater_stub \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=GW-Advanced DSU Updater Stub,O=OpenSource" >/dev/null 2>&1
fi

"${BUILD_TOOLS}/apksigner" sign \
  --ks "$KEYSTORE" \
  --ks-pass pass:android \
  --key-pass pass:android \
  --ks-key-alias miwear_updater_stub \
  --v1-signing-enabled true \
  --v2-signing-enabled true \
  --v3-signing-enabled true \
  --out "$OUT_APK" \
  "${WORK_DIR}/aligned.apk"

"${BUILD_TOOLS}/apksigner" verify --verbose "$OUT_APK" >/dev/null
ls -lh "$OUT_APK"
