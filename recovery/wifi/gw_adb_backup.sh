#!/usr/bin/env bash
# GW-Advanced Safe 64 MiB Chunked Partition Backup & Restore Helper (Host-side over Wi-Fi ADB)
#
# Avoids `adb exec-in` truncation bugs AND prevents /tmp RAM OOM on large partitions
# by streaming 64 MiB chunks via `adb push` / `adb pull` with per-chunk and full
# read-back SHA256 verification and Fail-Closed battery safety gates.
set -euo pipefail

CHUNK_MIB=64
CHUNK_BYTES=$((CHUNK_MIB * 1048576))

usage() {
    cat <<'EOF'
Usage:
  gw_adb_backup.sh backup  <adb-target> <partition-name> <local-output.img>
  gw_adb_backup.sh restore <adb-target> <partition-name> <local-input.img> --confirm-write [--force-ignore-battery]

Safety:
  - Refuses protected partitions (bootloader, PIT, modem, TEE, EFS, param, keydata).
  - Fail-Closed battery gate before writes:
      * Refuses if battery capacity is unreadable/unknown (unless --force-ignore-battery).
      * Requires >= 25% when discharging, or >= 15% when actively charging (wireless/wpc).
  - Verifies /tmp free space >= 80 MiB before chunked transfer (64 MiB chunks).
  - Verifies per-chunk SHA256 before writing and full read-back SHA256 after writing.
EOF
    exit 2
}

[[ $# -ge 4 ]] || usage
CMD="$1"
TARGET="$2"
PART="$3"
FILE="$4"
shift 4

CONFIRM=0
FORCE_BATT=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --confirm-write) CONFIRM=1; shift ;;
        --force-ignore-battery) FORCE_BATT=1; shift ;;
        *) echo "Unknown flag: $1" >&2; usage ;;
    esac
done

[[ "$PART" =~ ^[A-Za-z0-9_.-]+$ ]] || { echo "REFUSED: invalid partition name '$PART'" >&2; exit 1; }
PROTECTED_RE='^(sboot|bl|pit|modem|radio|cp_debug|tzsw|tzar|uh|harx|ldfw|keystorage|efs|sec_efs|cpefs|persistent|steady|up_param|param|bota|keydata|keyrefuge)$'
DEV="/dev/block/by-name/$PART"

adb_sh() {
    adb -s "$TARGET" shell "$@" | tr -d '\r'
}

check_tmp_space() {
    local avail_kb
    avail_kb="$(adb_sh "df -k /tmp | tail -n 1 | tr -s ' ' | cut -d' ' -f4")"
    if ! [[ "$avail_kb" =~ ^[0-9]+$ ]] || [[ "$avail_kb" -lt 81920 ]]; then
        echo "REFUSED: /tmp free space too low (${avail_kb:-unknown} KiB; need >= 81920 KiB for 64 MiB chunks)" >&2
        exit 1
    fi
}

if [[ "$CMD" == "backup" ]]; then
    check_tmp_space
    PART_BYTES="$(adb_sh "blockdev --getsize64 $DEV")"
    [[ "$PART_BYTES" =~ ^[0-9]+$ && "$PART_BYTES" -gt 0 ]] || { echo "ERROR: cannot determine size of $DEV" >&2; exit 1; }
    echo "[*] Partition $DEV size: $PART_BYTES bytes (chunked ${CHUNK_MIB} MiB transfer)"

    echo "[*] Computing remote SHA256 for $DEV..."
    REMOTE_HASH="$(adb_sh "sha256sum $DEV" | cut -d' ' -f1)"
    [[ -n "$REMOTE_HASH" ]] || { echo "ERROR: failed to hash $DEV" >&2; exit 1; }

    TMP_DIR="$(mktemp -d)"
    trap 'rm -rf "$TMP_DIR"' EXIT
    : > "$FILE"

    OFF_MIB=0
    TOTAL_MIB=$(( (PART_BYTES + 1048575) / 1048576 ))
    while [[ $OFF_MIB -lt $TOTAL_MIB ]]; do
        REM_MIB=$((TOTAL_MIB - OFF_MIB))
        CNT_MIB=$(( REM_MIB < CHUNK_MIB ? REM_MIB : CHUNK_MIB ))
        echo "[*] Pulling chunk offset=${OFF_MIB} MiB count=${CNT_MIB} MiB..."
        adb_sh "dd if=$DEV of=/tmp/gw_chunk.bin bs=1048576 skip=$OFF_MIB count=$CNT_MIB 2>/dev/null && sync"
        adb -s "$TARGET" pull /tmp/gw_chunk.bin "$TMP_DIR/chunk.bin" >/dev/null
        adb_sh "rm -f /tmp/gw_chunk.bin"
        cat "$TMP_DIR/chunk.bin" >> "$FILE"
        rm -f "$TMP_DIR/chunk.bin"
        OFF_MIB=$((OFF_MIB + CNT_MIB))
    done

    # Truncate to exact byte size if partition wasn't 1 MiB multiple
    truncate -s "$PART_BYTES" "$FILE"
    LOCAL_HASH="$(sha256sum "$FILE" | cut -d' ' -f1)"
    if [[ "$LOCAL_HASH" != "$REMOTE_HASH" ]]; then
        echo "ERROR: SHA256 mismatch! remote=$REMOTE_HASH local=$LOCAL_HASH" >&2
        exit 1
    fi
    echo "[+] Backup verified OK: $FILE ($PART_BYTES B, SHA256=$LOCAL_HASH)"
    exit 0
fi

if [[ "$CMD" == "restore" ]]; then
    if [[ "$PART" =~ $PROTECTED_RE ]]; then
        echo "REFUSED: partition '$PART' is protected (bootloader/modem/TEE/EFS/param). Do not write." >&2
        exit 1
    fi
    [[ "$CONFIRM" -eq 1 ]] || { echo "REFUSED: pass --confirm-write explicitly to write $DEV" >&2; exit 1; }
    [[ -f "$FILE" ]] || { echo "ERROR: input file not found: $FILE" >&2; exit 1; }

    # Fail-Closed Battery Gate
    CAP="$(adb_sh 'cat /sys/class/power_supply/battery/capacity 2>/dev/null || echo INVALID')"
    WIR_ON="$(adb_sh 'cat /sys/class/power_supply/wireless/online 2>/dev/null || echo 0')"
    WPC_ON="$(adb_sh 'cat /sys/class/power_supply/wpc/online 2>/dev/null || echo 0')"
    CHG_ON=0
    [[ "$WIR_ON" == "1" || "$WPC_ON" == "1" ]] && CHG_ON=1
    echo "[*] Remote battery: capacity=${CAP}% wireless_online=${WIR_ON} wpc_online=${WPC_ON}"

    if [[ "$FORCE_BATT" -ne 1 ]]; then
        if ! [[ "$CAP" =~ ^[0-9]+$ ]] || [[ "$CAP" -lt 0 || "$CAP" -gt 100 ]]; then
            echo "REFUSED (Fail-Closed): battery capacity unreadable ('${CAP}'). Pass --force-ignore-battery to override." >&2
            exit 1
        fi
        if [[ "$CHG_ON" -eq 1 && "$CAP" -lt 15 ]]; then
            echo "REFUSED: battery below 15% (${CAP}%) even while charging. Wait for charge before flashing." >&2
            exit 1
        fi
        if [[ "$CHG_ON" -eq 0 && "$CAP" -lt 25 ]]; then
            echo "REFUSED: battery below 25% (${CAP}%) and not wirelessly charging. Aborting write." >&2
            exit 1
        fi
    fi

    check_tmp_space
    PART_BYTES="$(adb_sh "blockdev --getsize64 $DEV")"
    SIZE_BYTES="$(stat -c %s "$FILE")"
    if ! [[ "$PART_BYTES" =~ ^[0-9]+$ ]] || [[ "$SIZE_BYTES" -gt "$PART_BYTES" ]]; then
        echo "REFUSED: image size ($SIZE_BYTES B) exceeds partition $DEV size (${PART_BYTES:-unknown} B)" >&2
        exit 1
    fi

    EXPECTED_HASH="$(sha256sum "$FILE" | cut -d' ' -f1)"
    echo "[*] Writing $FILE ($SIZE_BYTES B, SHA256=$EXPECTED_HASH) to $DEV in ${CHUNK_MIB} MiB chunks..."

    TMP_DIR="$(mktemp -d)"
    trap 'rm -rf "$TMP_DIR"' EXIT

    OFF_BYTES=0
    OFF_MIB=0
    while [[ $OFF_BYTES -lt $SIZE_BYTES ]]; do
        REM=$((SIZE_BYTES - OFF_BYTES))
        LEN=$(( REM < CHUNK_BYTES ? REM : CHUNK_BYTES ))
        dd if="$FILE" of="$TMP_DIR/chunk.bin" bs=1048576 skip="$OFF_MIB" count="$CHUNK_MIB" status=none
        LOCAL_CHASH="$(sha256sum "$TMP_DIR/chunk.bin" | cut -d' ' -f1)"
        echo "[*] Pushing chunk offset=${OFF_MIB} MiB ($LEN B)..."
        adb -s "$TARGET" push "$TMP_DIR/chunk.bin" /tmp/gw_chunk.bin >/dev/null
        REMOTE_CHASH="$(adb_sh 'sha256sum /tmp/gw_chunk.bin' | cut -d' ' -f1)"
        if [[ "$REMOTE_CHASH" != "$LOCAL_CHASH" ]]; then
            adb_sh "rm -f /tmp/gw_chunk.bin"
            echo "ERROR: chunk transfer hash mismatch at ${OFF_MIB} MiB! expected=$LOCAL_CHASH got=$REMOTE_CHASH" >&2
            exit 1
        fi
        adb_sh "dd if=/tmp/gw_chunk.bin of=$DEV bs=1048576 seek=$OFF_MIB conv=notrunc,fsync && sync && rm -f /tmp/gw_chunk.bin"
        rm -f "$TMP_DIR/chunk.bin"
        OFF_BYTES=$((OFF_BYTES + LEN))
        OFF_MIB=$((OFF_MIB + CHUNK_MIB))
    done

    echo "[*] Verifying full read-back SHA256 of $SIZE_BYTES bytes from $DEV..."
    READBACK_HASH="$(adb_sh "head -c $SIZE_BYTES $DEV | sha256sum" | cut -d' ' -f1)"
    if [[ "$READBACK_HASH" != "$EXPECTED_HASH" ]]; then
        echo "CRITICAL: READ-BACK MISMATCH! expected=$EXPECTED_HASH got=$READBACK_HASH" >&2
        echo "DO NOT REBOOT until a verified good image is restored!" >&2
        exit 1
    fi
    echo "[+] Write & read-back verified OK on $DEV (SHA256=$READBACK_HASH)"
    exit 0
fi

usage
