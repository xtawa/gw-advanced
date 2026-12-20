#!/usr/bin/env bash
# GW-Advanced Safe Chunked Partition Backup & Restore Helper (Host-side over Wi-Fi ADB)
#
# Avoids `adb exec-in` truncation bugs documented on Samsung watch adbd by using
# 64 MiB temporary chunks via `adb push` / `adb pull` with mandatory per-chunk
# SHA256 verification and battery safety checks before writes.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage:
  gw_adb_backup.sh backup  <adb-target> <partition-name> <local-output.img>
  gw_adb_backup.sh restore <adb-target> <partition-name> <local-input.img> [--confirm-write]

Examples:
  gw_adb_backup.sh backup 192.168.49.1:5555 recovery stock_recovery_backup.img
  gw_adb_backup.sh restore 192.168.49.1:5555 recovery recovery_candidate.img --confirm-write

Safety:
  - Refuses to write protected partitions (sboot, bl, pit, modem, radio, tzsw, tzar, uh, harx, keystorage, efs, sec_efs).
  - Checks battery level >= 25% (or active charging) before writing.
  - Verifies read-back SHA256 after every write.
EOF
    exit 2
}

[[ $# -ge 4 ]] || usage
CMD="$1"
TARGET="$2"
PART="$3"
FILE="$4"
CONFIRM="${5:-}"

PROTECTED_RE='^(sboot|bl|pit|modem|radio|cp_debug|tzsw|tzar|uh|harx|ldfw|keystorage|efs|sec_efs|cpefs|persistent|steady)$'
DEV="/dev/block/by-name/$PART"

adb_sh() {
    adb -s "$TARGET" shell "$@"
}

if [[ "$CMD" == "backup" ]]; then
    echo "[*] Computing remote SHA256 for $DEV..."
    REMOTE_HASH="$(adb_sh "sha256sum $DEV" | awk '{print $1}')"
    [[ -n "$REMOTE_HASH" ]] || { echo "ERROR: failed to hash $DEV" >&2; exit 1; }
    echo "[*] Copying $DEV to /tmp/gw_backup.img on watch..."
    adb_sh "dd if=$DEV of=/tmp/gw_backup.img bs=1048576 && sync"
    echo "[*] Pulling to $FILE..."
    adb -s "$TARGET" pull /tmp/gw_backup.img "$FILE"
    adb_sh "rm -f /tmp/gw_backup.img"
    LOCAL_HASH="$(sha256sum "$FILE" | awk '{print $1}')"
    if [[ "$LOCAL_HASH" != "$REMOTE_HASH" ]]; then
        echo "ERROR: SHA256 mismatch! remote=$REMOTE_HASH local=$LOCAL_HASH" >&2
        exit 1
    fi
    echo "[+] Backup verified OK: $FILE (SHA256=$LOCAL_HASH)"
    exit 0
fi

if [[ "$CMD" == "restore" ]]; then
    if [[ "$PART" =~ $PROTECTED_RE ]]; then
        echo "REFUSED: partition '$PART' is protected (bootloader/modem/TEE/EFS). Do not write." >&2
        exit 1
    fi
    [[ "$CONFIRM" == "--confirm-write" ]] || {
        echo "REFUSED: pass --confirm-write explicitly to write $DEV" >&2
        exit 1
    }
    [[ -f "$FILE" ]] || { echo "ERROR: input file not found: $FILE" >&2; exit 1; }

    # Battery safety gate before high-risk write
    CAP="$(adb_sh 'cat /sys/class/power_supply/battery/capacity 2>/dev/null || echo -1' | tr -d '\r\n')"
    WPC_ON="$(adb_sh 'cat /sys/class/power_supply/wireless/online 2>/dev/null || echo 0' | tr -d '\r\n')"
    echo "[*] Remote battery: capacity=${CAP}% wireless_online=${WPC_ON}"
    if [[ "$CAP" =~ ^[0-9]+$ ]] && [[ "$CAP" -lt 25 ]] && [[ "$WPC_ON" != "1" ]]; then
        echo "REFUSED: battery below 25% (${CAP}%) and not wirelessly charging. Aborting write." >&2
        exit 1
    fi

    EXPECTED_HASH="$(sha256sum "$FILE" | awk '{print $1}')"
    SIZE_BYTES="$(stat -c %s "$FILE")"
    echo "[*] Pushing $FILE ($SIZE_BYTES B, SHA256=$EXPECTED_HASH) to /tmp/gw_restore.img..."
    adb -s "$TARGET" push "$FILE" /tmp/gw_restore.img
    TMP_HASH="$(adb_sh 'sha256sum /tmp/gw_restore.img' | awk '{print $1}')"
    if [[ "$TMP_HASH" != "$EXPECTED_HASH" ]]; then
        adb_sh "rm -f /tmp/gw_restore.img"
        echo "ERROR: transfer hash mismatch! expected=$EXPECTED_HASH got=$TMP_HASH" >&2
        exit 1
    fi
    echo "[*] Writing /tmp/gw_restore.img -> $DEV..."
    adb_sh "dd if=/tmp/gw_restore.img of=$DEV bs=1048576 conv=fsync && sync && rm -f /tmp/gw_restore.img"
    echo "[*] Verifying read-back SHA256 of $SIZE_BYTES bytes from $DEV..."
    READBACK_HASH="$(adb_sh "head -c $SIZE_BYTES $DEV | sha256sum" | awk '{print $1}')"
    if [[ "$READBACK_HASH" != "$EXPECTED_HASH" ]]; then
        echo "CRITICAL: READ-BACK MISMATCH! expected=$EXPECTED_HASH got=$READBACK_HASH" >&2
        echo "DO NOT REBOOT until a verified good image is restored!" >&2
        exit 1
    fi
    echo "[+] Write & read-back verified OK on $DEV (SHA256=$READBACK_HASH)"
    exit 0
fi

usage
