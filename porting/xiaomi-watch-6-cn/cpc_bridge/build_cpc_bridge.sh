#!/usr/bin/env bash
# Compile the open-source MiwearCPCBridge Java sources into cpc_bridge.dex (SDK 35)
# and execute a host JVM crypto/protobuf self-test.
#
# Usage:
#   ./build_cpc_bridge.sh <out_dir> [android_jar] [d8_bin]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <out_dir> [android_jar] [d8_bin]" >&2
  exit 2
fi

OUT_DIR="$1"
ANDROID_JAR="${2:-/opt/android-sdk/platforms/android-35/android.jar}"
D8_BIN="${3:-/opt/android-sdk/build-tools/35.0.0/d8}"

for f in "$ANDROID_JAR" "$D8_BIN"; do
  if [ ! -e "$f" ]; then
    echo "[ERROR] Missing build tool: $f" >&2
    exit 1
  fi
done

CLASSES_DIR="${OUT_DIR}/classes"
rm -rf "$CLASSES_DIR"
mkdir -p "$CLASSES_DIR"

echo "=== [1/3] Compiling MiwearCPCBridge Java sources (Java 11 / Android 15 SDK 35) ==="
javac --release 11 \
  -Xlint:all -Xlint:-deprecation \
  -cp "$ANDROID_JAR" \
  -d "$CLASSES_DIR" \
  "${SCRIPT_DIR}/stubs/com/xiaomi/miwear/service/IMiWearService.java" \
  "${SCRIPT_DIR}/stubs/com/xiaomi/miwear/service/IMiWearServiceCallback.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/ProtoUtils.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/MiFitnessCrypto.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/McuSettingsStore.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/HealthSensorBridge.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/WearNotificationHandler.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/PairingBeaconHandler.java" \
  "${SCRIPT_DIR}/src/com/miwear/server/MiwearCPCBridge.java"

echo "=== [2/3] Running host JVM self-test on ProtoUtils + MiFitnessCrypto ==="
cat > "${OUT_DIR}/SelfTest.java" <<'EOF'
import com.miwear.server.MiFitnessCrypto;
import com.miwear.server.ProtoUtils;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.KeyPair;
import java.util.Arrays;

public class SelfTest {
    public static void main(String[] args) throws Exception {
        // 1. Protobuf round-trip
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, 42);
        ProtoUtils.writeStringField(out, 2, "lingxi-OS4.0");
        ProtoUtils.writeBytesField(out, 3, new byte[] {1, 2, 3, 4});
        byte[] wire = out.toByteArray();
        if (ProtoUtils.extractVarintField(wire, 1, -1) != 42) throw new AssertionError("varint");
        if (!"lingxi-OS4.0".equals(ProtoUtils.extractStringField(wire, 2))) throw new AssertionError("string");
        if (!Arrays.equals(new byte[] {1, 2, 3, 4}, ProtoUtils.extractLengthDelimitedField(wire, 3))) {
            throw new AssertionError("bytes");
        }

        // 2. CRC-16/IBM check vector ("123456789" -> 0xBB3D)
        int crc = MiFitnessCrypto.computeCrc16("123456789".getBytes(StandardCharsets.US_ASCII));
        if (crc != 0xBB3D) {
            throw new AssertionError("CRC16 mismatch: got 0x" + Integer.toHexString(crc));
        }

        // 3. ECDH P-256 + HKDF-SHA256 + Mi-CCM encrypt/decrypt + tamper rejection
        KeyPair kpA = MiFitnessCrypto.generateEcdhP256KeyPair();
        KeyPair kpB = MiFitnessCrypto.generateEcdhP256KeyPair();
        byte[] secA = MiFitnessCrypto.ecdhSharedSecret(kpA, MiFitnessCrypto.prepend04(MiFitnessCrypto.ecdhPubRaw64(kpB)));
        byte[] secB = MiFitnessCrypto.ecdhSharedSecret(kpB, MiFitnessCrypto.prepend04(MiFitnessCrypto.ecdhPubRaw64(kpA)));
        if (!Arrays.equals(secA, secB)) throw new AssertionError("ECDH secret mismatch");

        byte[] okm = MiFitnessCrypto.hkdfSha256(secA, new byte[32], "miwear-auth".getBytes(StandardCharsets.UTF_8), 48);
        byte[] key16 = Arrays.copyOfRange(okm, 0, 16);
        byte[] nonce12 = new byte[] {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
        byte[] aad = "bind-data".getBytes(StandardCharsets.UTF_8);
        byte[] pt = "userId=123456789".getBytes(StandardCharsets.UTF_8);
        byte[] ct = MiFitnessCrypto.miCcmEncrypt(key16, nonce12, aad, pt);
        byte[] dec = MiFitnessCrypto.miCcmDecrypt(key16, nonce12, aad, ct);
        if (!Arrays.equals(pt, dec)) throw new AssertionError("Mi-CCM round-trip failed");
        ct[0] ^= 0x01;
        if (MiFitnessCrypto.miCcmDecrypt(key16, nonce12, aad, ct) != null) {
            throw new AssertionError("Mi-CCM failed to reject tampered ciphertext");
        }
        System.out.println("[PASS] ProtoUtils + CRC16(0xBB3D) + ECDH P-256 + HKDF-SHA256 + Mi-CCM self-test");
    }
}
EOF
javac --release 11 -cp "$CLASSES_DIR" -d "$OUT_DIR" "${OUT_DIR}/SelfTest.java"
java -cp "${CLASSES_DIR}:${OUT_DIR}" SelfTest

echo "=== [3/3] Packaging cpc_bridge.dex (excluding compile-only AIDL stubs) ==="
rm -rf "${CLASSES_DIR}/com/xiaomi"
DEX_OUT="${OUT_DIR}/dex_stage"
rm -rf "$DEX_OUT"
mkdir -p "$DEX_OUT"

mapfile -t CLASS_FILES < <(find "$CLASSES_DIR" -name "*.class" | sort)
"$D8_BIN" --min-api 34 --lib "$ANDROID_JAR" --output "$DEX_OUT" "${CLASS_FILES[@]}"
cp "${DEX_OUT}/classes.dex" "${OUT_DIR}/cpc_bridge.dex"
ls -lh "${OUT_DIR}/cpc_bridge.dex"
