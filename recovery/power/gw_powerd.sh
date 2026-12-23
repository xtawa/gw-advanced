#!/system/bin/sh
# GW-Advanced SM-L705F Battery & CPS4019 Wireless Charging Monitor (Read-Only)
#
# Reads Samsung Exynos W1000 power_supply sysfs nodes:
#   - battery (sec-battery)
#   - wireless / wpc (cps4019-charger; checks `online`, NEVER `present`)
#   - s2mpw05-charger / s2mpw05-fuelgauge (fallback/detail)
#
# Strict safety rules:
#   - Read-only: NEVER modifies thermal thresholds, voltage limits, or protection nodes.
#   - Honest telemetry: unreadable metrics report N/A or Unknown, never fabricated numbers.
#   - Never triggers abrupt shutdown during active partition operations.

GW_PSY_ROOT="${GW_PSY_ROOT:-/sys/class/power_supply}"
GW_POWER_STATE="${GW_POWER_STATE:-/tmp/gw_power.state}"
GW_POWER_LOG="${GW_POWER_LOG:-/tmp/gw_powerd.log}"
GW_POWER_INTERVAL="${GW_POWER_INTERVAL:-3}"
GW_ONCE="${GW_ONCE:-0}"

# This is telemetry provenance, not an authorization or a boot decision. A
# model/build property alone does not identify the active vendor power drivers.
GW_MODULE_NOTES_ROOT="${GW_MODULE_NOTES_ROOT:-/sys/module}"
power_cmd() {
    if command -v "$1" >/dev/null 2>&1; then
        "$@"
    elif command -v toybox >/dev/null 2>&1; then
        toybox "$@"
    else
        return 127
    fi
}
get_stock_prop() {
    if command -v getprop >/dev/null 2>&1; then
        getprop "$1"
    elif command -v toolbox >/dev/null 2>&1; then
        toolbox getprop "$1"
    else
        power_cmd getprop "$1"
    fi
}
note_hex() {
    [ -r "$1" ] || return 1
    power_cmd od -An -v -tx1 "$1" 2>/dev/null | power_cmd tr -d ' \r\n\t'
}
BZF4_IDENTITY=0
_gw_model="$(get_stock_prop ro.product.system.model 2>/dev/null)"
[ -n "$_gw_model" ] || _gw_model="$(get_stock_prop ro.product.model 2>/dev/null)"
_gw_inc="$(get_stock_prop ro.build.version.incremental 2>/dev/null)"
_gw_base="$(get_stock_prop ro.gw.firmware_baseline 2>/dev/null)"
if [ "$_gw_model" = "SM-L705F" ] &&
   { [ "$_gw_inc" = "L705FXXS3BZF4" ] || [ "$_gw_base" = "L705FXXS3BZF4" ]; }; then
    BZF4_IDENTITY=1
fi
# The complete GNU ELF note (header + build ID) from each exact stock module.
# Recheck notes on each sample: either driver may be absent or probed late.
read_unit_profile() {
    UNIT_PROFILE=unverified
    BATT_VOLTAGE_DEFAULT=unknown
    BATT_CURRENT_DEFAULT=unknown
    [ "$BZF4_IDENTITY" = 1 ] || return 0
    [ "$(note_hex "$GW_MODULE_NOTES_ROOT/sec_battery/notes/.note.gnu.build-id")" = \
        040000001400000003000000474e55005844ebce1093acc00e8a6b965273260e84527a53 ] || return 0
    [ "$(note_hex "$GW_MODULE_NOTES_ROOT/s2mpw05_fuelgauge/notes/.note.gnu.build-id")" = \
        040000001400000003000000474e5500acd8194b08250ff4455ee6ae823967eb16787eae ] || return 0
    UNIT_PROFILE=sm-l705f-bzf4
    BATT_VOLTAGE_DEFAULT=uV
    BATT_CURRENT_DEFAULT=mA
}

read_node() {
    if [ -r "$1" ]; then
        power_cmd tr -d '\r\n' < "$1" 2>/dev/null
    fi
}

is_int() {
    case "$1" in
        ''|'-') return 1 ;;
        -*[!0-9]*) return 1 ;;
        *[!0-9]*)
            case "$1" in
                -[0-9]*)
                    rest="${1#-}"
                    case "$rest" in *[!0-9]*) return 1 ;; *) return 0 ;; esac
                    ;;
                *) return 1 ;;
            esac
            ;;
        *) return 0 ;;
    esac
}

# Convert only an explicitly identified source/units pair. The Samsung exports
# are unverified on this firmware: keep raw evidence rather than guessing units.
# M_MILLI is signed; M_FRAC is the unsigned remainder in microunits.
read_metric() {
    M_SOURCE=battery
    M_UNIT=$2
    value=$(read_node "$BATT/$1")
    if [ -z "$value" ]; then
        M_SOURCE=s2mpw05-fuelgauge
        M_UNIT=$3
        value=$(read_node "$FG/$1")
    fi
    if [ -z "$value" ]; then M_SOURCE=none; M_UNIT=unknown; fi
    case "$1:$M_UNIT" in
        voltage_now:uV|voltage_now:mV|current_now:uA|current_now:mA) ;;
        *) M_UNIT=unknown ;;
    esac
    M_RAW=N/A; M_MILLI=N/A; M_FRAC=0
    # Canonical decimal only: never evaluate a sysfs string as shell arithmetic.
    digits=$value; minus=
    case "$digits" in -*) minus=-; digits=${digits#-} ;; +*) digits=${digits#+} ;; esac
    case "$digits" in ''|*[!0-9]*) return ;; esac
    while [ "${digits#0}" != "$digits" ]; do digits=${digits#0}; done
    if [ -z "$digits" ]; then digits=0; minus=; fi
    M_RAW=$minus$digits
    # Deliberately wider than a watch reading; avoid signed-32-bit overflow.
    [ "${#digits}" -le 9 ] || return
    if [ "$1" = voltage_now ] && [ "$minus" = - ]; then return; fi
    case "$M_UNIT" in
        uA|uV) whole=$((digits / 1000)); M_FRAC=$((digits % 1000)) ;;
        mA|mV) whole=$digits ;;
        *) return ;;
    esac
    if [ "$whole" = 0 ]; then M_MILLI=0; else M_MILLI=$minus$whole; fi
}

poll_once() {
    BATT="$GW_PSY_ROOT/battery"
    FG="$GW_PSY_ROOT/s2mpw05-fuelgauge"
    WIR="$GW_PSY_ROOT/wireless"
    WPC="$GW_PSY_ROOT/wpc"
    CHG="$GW_PSY_ROOT/s2mpw05-charger"

    # Battery capacity (%)
    RAW_CAP="$(read_node "$BATT/capacity")"
    [ -z "$RAW_CAP" ] && RAW_CAP="$(read_node "$FG/capacity")"
    if is_int "$RAW_CAP" && [ "$RAW_CAP" -ge 0 ] && [ "$RAW_CAP" -le 100 ]; then
        CAPACITY="$RAW_CAP"
    else
        CAPACITY="N/A"
    fi

    # Status & health (trust kernel string; never synthesize Full from Not charging)
    STATUS="$(read_node "$BATT/status")"
    [ -z "$STATUS" ] && STATUS="Unknown"

    HEALTH="$(read_node "$BATT/health")"
    [ -z "$HEALTH" ] && HEALTH="Unknown"

    CHARGE_TYPE="$(read_node "$BATT/charge_type")"
    [ -z "$CHARGE_TYPE" ] && CHARGE_TYPE="$(read_node "$CHG/charge_type")"
    [ -z "$CHARGE_TYPE" ] && CHARGE_TYPE="N/A"

    # Wireless charger presence: ALWAYS check `online`, NEVER `present`
    # (Samsung wireless driver keeps `present=1` permanently to indicate receiver hardware)
    WIR_ON="$(read_node "$WIR/online")"
    WPC_ON="$(read_node "$WPC/online")"
    CHG_ON="$(read_node "$CHG/online")"
    USB_ON="$(read_node "$GW_PSY_ROOT/usb/online")"

    CHARGER_ONLINE="0"
    CHARGER_SOURCE="None"
    if [ "$WIR_ON" = "1" ] || [ "$WPC_ON" = "1" ]; then
        CHARGER_ONLINE="1"
        CHARGER_SOURCE="Wireless"
    elif [ "$CHG_ON" = "1" ] || [ "$USB_ON" = "1" ]; then
        CHARGER_ONLINE="1"
        CHARGER_SOURCE="Wired"
    elif [ -z "$WIR_ON" ] && [ -z "$WPC_ON" ] && [ -z "$CHG_ON" ] && [ -z "$USB_ON" ]; then
        CHARGER_ONLINE="Unknown"
        CHARGER_SOURCE="Unknown"
    fi

    # Temperature: Samsung sec-battery reports tenths of deg C (e.g., 345 -> 34.5 C)
    RAW_TEMP="$(read_node "$BATT/temp")"
    [ -z "$RAW_TEMP" ] && RAW_TEMP="$(read_node "$FG/temp")"
    TEMP_ALERT="NONE"
    if is_int "$RAW_TEMP"; then
        TEMP_RAW="$RAW_TEMP"
        if [ "$RAW_TEMP" -lt 0 ]; then
            abs_t=$(( -RAW_TEMP ))
            TEMP_C="-$((abs_t / 10)).$((abs_t % 10))"
        else
            TEMP_C="$((RAW_TEMP / 10)).$((RAW_TEMP % 10))"
        fi
        # cps4019,tx-off-high-temp = 480 (48.0 C) in SM-L705F DTBO
        if [ "$RAW_TEMP" -ge 460 ]; then
            TEMP_ALERT="HIGH"
        elif [ "$RAW_TEMP" -ge 420 ]; then
            TEMP_ALERT="WARN"
        elif [ "$RAW_TEMP" -le 0 ]; then
            TEMP_ALERT="COLD"
        fi
    else
        TEMP_RAW="N/A"
        TEMP_C="N/A"
    fi

    # This stock profile is valid only for the battery node. The exact stock
    # fuel-gauge descriptor exposes ONLINE, not these two internal getters.
    read_unit_profile
    read_metric voltage_now "${GW_BATT_VOLTAGE_UNIT:-$BATT_VOLTAGE_DEFAULT}" "${GW_FG_VOLTAGE_UNIT:-unknown}"
    VOLT_RAW=$M_RAW; VOLT_UNIT=$M_UNIT; VOLT_SOURCE=$M_SOURCE; VOLT_MV=$M_MILLI
    # The verified stock manager can cache 0 on a missing/failed gauge read.
    # Continue to report the raw value, but do not claim a measured 0 V pack.
    if [ "$UNIT_PROFILE" = sm-l705f-bzf4 ] && [ "$VOLT_SOURCE" = battery ] && [ "$VOLT_RAW" = 0 ]; then
        VOLT_MV=N/A
    fi
    read_metric current_now "${GW_BATT_CURRENT_UNIT:-$BATT_CURRENT_DEFAULT}" "${GW_FG_CURRENT_UNIT:-unknown}"
    CURR_RAW=$M_RAW; CURR_UNIT=$M_UNIT; CURR_SOURCE=$M_SOURCE; CURR_MA=$M_MILLI

    # Battery-pack estimate only, not pad input. Keep sub-mA current when
    # calculating integer mW. Split products for 32-bit recovery shells and
    # decline an out-of-range result instead of overflowing into a plausible one.
    BATT_EST_MW="N/A"
    if is_int "$VOLT_MV" && is_int "$CURR_MA"; then
        abs_ma=${CURR_MA#-}
        if [ "$abs_ma" = 0 ] || [ "$VOLT_MV" -le "$((2147483647 / abs_ma))" ]; then
            vi=$((VOLT_MV * abs_ma))
            rem=$(((vi % 1000) * 1000))
            if [ "$M_FRAC" = 0 ] || [ "$VOLT_MV" -le "$(((2147483647 - rem) / M_FRAC))" ]; then
                BATT_EST_MW=$((vi / 1000 + (rem + VOLT_MV * M_FRAC) / 1000000))
            fi
        fi
    fi

    # Optional charge counters
    CHG_CTR="$(read_node "$BATT/charge_counter")"
    [ -z "$CHG_CTR" ] && CHG_CTR="N/A"
    CHG_FULL="$(read_node "$BATT/charge_full")"
    [ -z "$CHG_FULL" ] && CHG_FULL="N/A"
    CHG_DESIGN="$(read_node "$BATT/charge_full_design")"
    [ -z "$CHG_DESIGN" ] && CHG_DESIGN="N/A"

    # Battery level alert (advisory only; never forces poweroff)
    BATT_ALERT="NONE"
    if is_int "$CAPACITY" && [ "$CHARGER_ONLINE" != "1" ]; then
        if [ "$CAPACITY" -le 8 ]; then
            BATT_ALERT="CRITICAL"
        elif [ "$CAPACITY" -le 15 ]; then
            BATT_ALERT="LOW"
        fi
    fi

    # Safe-to-flash advisory gate: capacity >= 25%, OR (>= 15% AND a charger reports online), and not overheated
    FLASH_SAFE="UNKNOWN"
    if [ "$TEMP_ALERT" = "HIGH" ]; then
        FLASH_SAFE="BLOCK_TEMP"
    elif is_int "$CAPACITY"; then
        if [ "$CAPACITY" -ge 25 ] || { [ "$CHARGER_ONLINE" = "1" ] && [ "$CAPACITY" -ge 15 ]; }; then
            FLASH_SAFE="OK"
        else
            FLASH_SAFE="LOW_BATT"
        fi
    fi

    WIR_STATE="${WIR_ON:-N/A}"
    WPC_STATE="${WPC_ON:-N/A}"

    printf 'CAPACITY=%s\nSTATUS=%s\nHEALTH=%s\nCHARGE_TYPE=%s\nCHARGER_ONLINE=%s\nCHARGER_SOURCE=%s\nWIRELESS_ONLINE=%s\nWPC_ONLINE_RAW=%s\nTEMP_RAW=%s\nTEMP_C=%s\nTEMP_ALERT=%s\nUNIT_PROFILE=%s\nVOLT_RAW=%s\nVOLT_UNIT=%s\nVOLT_SOURCE=%s\nVOLT_MV=%s\nCURR_RAW=%s\nCURR_UNIT=%s\nCURR_SOURCE=%s\nCURR_MA=%s\nBATT_EST_MW=%s\nCHARGE_COUNTER=%s\nCHARGE_FULL=%s\nCHARGE_FULL_DESIGN=%s\nBATT_ALERT=%s\nFLASH_SAFE=%s\n' \
        "$CAPACITY" "$STATUS" "$HEALTH" "$CHARGE_TYPE" "$CHARGER_ONLINE" "$CHARGER_SOURCE" \
        "$WIR_STATE" "$WPC_STATE" "$TEMP_RAW" "$TEMP_C" "$TEMP_ALERT" "$UNIT_PROFILE" \
        "$VOLT_RAW" "$VOLT_UNIT" "$VOLT_SOURCE" "$VOLT_MV" \
        "$CURR_RAW" "$CURR_UNIT" "$CURR_SOURCE" "$CURR_MA" "$BATT_EST_MW" \
        "$CHG_CTR" "$CHG_FULL" "$CHG_DESIGN" "$BATT_ALERT" "$FLASH_SAFE" \
        > "${GW_POWER_STATE}.new"
    power_cmd mv "${GW_POWER_STATE}.new" "$GW_POWER_STATE"

    CUR_SIG="${CHARGER_SOURCE}:${WIR_STATE}:${WPC_STATE}:${STATUS}:${BATT_ALERT}:${TEMP_ALERT}"
    if [ "$CUR_SIG" != "$PREV_SIG" ]; then
        echo "gw_powerd: cap=${CAPACITY}% status=${STATUS} src=${CHARGER_SOURCE} wir=${WIR_STATE} wpc=${WPC_STATE} temp=${TEMP_C}C v=${VOLT_MV}mV i=${CURR_MA}mA profile=${UNIT_PROFILE} batt_alert=${BATT_ALERT} temp_alert=${TEMP_ALERT}" >> "$GW_POWER_LOG"
        PREV_SIG="$CUR_SIG"
    fi
}

PREV_SIG=""
echo "gw_powerd: starting monitor on $GW_PSY_ROOT" >> "$GW_POWER_LOG"

while :; do
    poll_once
    [ "$GW_ONCE" = "1" ] && exit 0
    power_cmd sleep "$GW_POWER_INTERVAL" || exit 1
done
