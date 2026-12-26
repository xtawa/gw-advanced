#!/system/bin/sh
# =============================================================================
# OWW251 DSU post-fs-data Seeder:
#   1. Seeds BakaSU userspace daemon (/data/adb/ksud) from /system/etc/bakasu/ksud
#      for the host SM-L705F kernel's built-in BakaSU/KernelSU subsystem.
#   2. Seeds stock /system/reserve/* (22 built-in WatchFaces + 24 ColorOS Hey*
#      apps including HeyThemeStore + 7 3rd-party apps) into /data/app/ before
#      PackageManagerService scans /data/app, with /data free-space tiers so
#      both fresh 4 GiB DSU userdata and tight upgrades stay safe.
# =============================================================================

LOG="/cache/oww251_reserve_seed.log"
RESERVE_DIR="/system/reserve"
DATA_APP="/data/app"
SENTINEL="/data/system/.gw_reserve_seeded"
BAKASU_KSUD_SRC="/system/etc/bakasu/ksud"
BAKASU_KSUD_DST="/data/adb/ksud"

log_msg() {
    echo "[$(cat /proc/uptime 2>/dev/null || echo 0)] $*" >> "$LOG" 2>/dev/null || true
    /system/bin/log -p i -t gw_seed_reserve "$*" 2>/dev/null || true
}

# 1. Seed /data/adb/ksud for host kernel's built-in BakaSU/KernelSU
if [ -f "$BAKASU_KSUD_SRC" ]; then
    mkdir -p /data/adb /data/adb/modules 2>/dev/null || true
    chmod 0700 /data/adb 2>/dev/null || true
    chmod 0755 /data/adb/modules 2>/dev/null || true
    chown 0:0 /data/adb /data/adb/modules 2>/dev/null || true

    need_ksud=0
    if [ ! -x "$BAKASU_KSUD_DST" ]; then
        need_ksud=1
    else
        src_sz="$(wc -c < "$BAKASU_KSUD_SRC" 2>/dev/null | tr -d ' ' || echo 0)"
        dst_sz="$(wc -c < "$BAKASU_KSUD_DST" 2>/dev/null | tr -d ' ' || echo 0)"
        [ "$src_sz" != "$dst_sz" ] && need_ksud=1
    fi
    if [ "$need_ksud" -eq 1 ]; then
        if cp "$BAKASU_KSUD_SRC" "${BAKASU_KSUD_DST}.tmp" 2>/dev/null &&
           chmod 0755 "${BAKASU_KSUD_DST}.tmp" 2>/dev/null &&
           chown 0:0 "${BAKASU_KSUD_DST}.tmp" 2>/dev/null &&
           mv "${BAKASU_KSUD_DST}.tmp" "$BAKASU_KSUD_DST" 2>/dev/null; then
            log_msg "Seeded ${BAKASU_KSUD_DST} from ${BAKASU_KSUD_SRC}"
        else
            rm -f "${BAKASU_KSUD_DST}.tmp" 2>/dev/null || true
            log_msg "WARN: failed to seed ${BAKASU_KSUD_DST}"
        fi
    fi
fi

# 2. Seed /system/reserve/* -> /data/app/ once (matches stock /system/bin/preset.sh layout)
if [ -f "$SENTINEL" ]; then
    exit 0
fi

if [ ! -d "$RESERVE_DIR" ] || [ ! -d "$DATA_APP" ]; then
    log_msg "Skip reserve seed: reserve_dir=$([ -d "$RESERVE_DIR" ] && echo ok || echo missing) data_app=$([ -d "$DATA_APP" ] && echo ok || echo missing)"
    exit 0
fi

FREE_KB="$(df -Pk /data 2>/dev/null | awk 'NR==2 {print $4}' || true)"
case "${FREE_KB:-}" in
    ''|*[!0-9]*)
        FREE_KB="$(stat -f -c '%a %S' /data 2>/dev/null | awk '{print int(($1 * $2) / 1024)}' || echo 0)"
        ;;
esac
case "${FREE_KB:-}" in
    ''|*[!0-9]*) FREE_KB=0 ;;
esac

if [ "$FREE_KB" -ge 1100000 ]; then
    TIER="all"
elif [ "$FREE_KB" -ge 600000 ]; then
    TIER="watchfaces_hey_alipay"
elif [ "$FREE_KB" -ge 250000 ]; then
    TIER="watchfaces_core"
else
    log_msg "WARN: /data free=${FREE_KB} KiB (<250 MiB); skipping reserve seed"
    exit 0
fi

log_msg "Starting reserve seed (tier=${TIER}, data_free_kb=${FREE_KB})"

should_seed_dir() {
    name="$1"
    case "$TIER" in
        all)
            return 0
            ;;
        watchfaces_hey_alipay)
            case "$name" in
                WatchFace*|Hey*|AliPay) return 0 ;;
                *) return 1 ;;
            esac
            ;;
        watchfaces_core)
            case "$name" in
                WatchFace*|HeyThemeStore|HeyClock|HeyWeather|HeySports|HeyHeartRate|HeySleep|HeyHealthDaily|HeyCalendar|HeyFlashLight)
                    return 0
                    ;;
                *)
                    return 1
                    ;;
            esac
            ;;
    esac
    return 1
}

copied=0
skipped=0
failed=0
for src in "${RESERVE_DIR}"/*; do
    [ -d "$src" ] || continue
    name="$(basename "$src")"
    if ! should_seed_dir "$name"; then
        continue
    fi
    dst="${DATA_APP}/${name}"
    if [ -d "$dst" ]; then
        skipped=$((skipped + 1))
        continue
    fi
    tmp="${DATA_APP}/.${name}.seedtmp"
    rm -rf "$tmp" 2>/dev/null || true
    if cp -r "$src" "$tmp" 2>/dev/null; then
        chown -R 1000:1000 "$tmp" 2>/dev/null || true
        find "$tmp" -type d -exec chmod 0755 {} + 2>/dev/null || chmod -R 0755 "$tmp" 2>/dev/null || true
        find "$tmp" -type f -exec chmod 0644 {} + 2>/dev/null || true
        if mv "$tmp" "$dst" 2>/dev/null; then
            /system/bin/restorecon -RF "$dst" 2>/dev/null || true
            copied=$((copied + 1))
        else
            rm -rf "$tmp" 2>/dev/null || true
            failed=$((failed + 1))
        fi
    else
        rm -rf "$tmp" 2>/dev/null || true
        failed=$((failed + 1))
    fi
done

log_msg "Reserve seed complete: tier=${TIER} copied=${copied} skipped=${skipped} failed=${failed}"

if [ -d "${DATA_APP}/HeyThemeStore" ] && [ "$((copied + skipped))" -gt 0 ]; then
    mkdir -p /data/system 2>/dev/null || true
    echo "tier=${TIER} copied=${copied} skipped=${skipped} failed=${failed}" > "$SENTINEL" 2>/dev/null || true
    chmod 0644 "$SENTINEL" 2>/dev/null || true
fi

exit 0
