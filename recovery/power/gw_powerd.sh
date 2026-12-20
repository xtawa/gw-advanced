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

read_node() {
    if [ -r "$1" ]; then
        tr -d '\r\n' < "$1" 2>/dev/null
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

    # Voltage (normalize uV -> mV if magnitude > 100000)
    RAW_V="$(read_node "$BATT/voltage_now")"
    [ -z "$RAW_V" ] && RAW_V="$(read_node "$FG/voltage_now")"
    if is_int "$RAW_V"; then
        if [ "$RAW_V" -gt 100000 ]; then
            VOLT_MV=$((RAW_V / 1000))
        else
            VOLT_MV="$RAW_V"
        fi
    else
        VOLT_MV="N/A"
    fi

    # Current (normalize uA -> mA if |val| > 10000; preserve raw sign transparently)
    RAW_I="$(read_node "$BATT/current_now")"
    [ -z "$RAW_I" ] && RAW_I="$(read_node "$FG/current_now")"
    if is_int "$RAW_I"; then
        abs_i="$RAW_I"
        [ "$abs_i" -lt 0 ] && abs_i=$(( -abs_i ))
        if [ "$abs_i" -gt 10000 ]; then
            CURR_MA=$((RAW_I / 1000))
        else
            CURR_MA="$RAW_I"
        fi
    else
        CURR_MA="N/A"
    fi

    # Battery pack electrical estimate only (mW = mV * |mA| / 1000); NOT labeled as WPC pad input power
    if is_int "$VOLT_MV" && is_int "$CURR_MA"; then
        abs_ma="$CURR_MA"
        [ "$abs_ma" -lt 0 ] && abs_ma=$(( -abs_ma ))
        BATT_EST_MW=$(( (VOLT_MV * abs_ma) / 1000 ))
    else
        BATT_EST_MW="N/A"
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

    # Safe-to-flash advisory gate: capacity >= 25%, OR (>= 15% AND actively charging), and not overheated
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

    cat <<EOF > "${GW_POWER_STATE}.new"
CAPACITY=$CAPACITY
STATUS=$STATUS
HEALTH=$HEALTH
CHARGE_TYPE=$CHARGE_TYPE
CHARGER_ONLINE=$CHARGER_ONLINE
CHARGER_SOURCE=$CHARGER_SOURCE
TEMP_RAW=$TEMP_RAW
TEMP_C=$TEMP_C
TEMP_ALERT=$TEMP_ALERT
VOLT_MV=$VOLT_MV
CURR_MA=$CURR_MA
BATT_EST_MW=$BATT_EST_MW
CHARGE_COUNTER=$CHG_CTR
CHARGE_FULL=$CHG_FULL
CHARGE_FULL_DESIGN=$CHG_DESIGN
BATT_ALERT=$BATT_ALERT
FLASH_SAFE=$FLASH_SAFE
EOF
    mv "${GW_POWER_STATE}.new" "$GW_POWER_STATE"

    CUR_SIG="${CHARGER_SOURCE}:${STATUS}:${BATT_ALERT}:${TEMP_ALERT}"
    if [ "$CUR_SIG" != "$PREV_SIG" ]; then
        echo "gw_powerd: cap=${CAPACITY}% status=${STATUS} src=${CHARGER_SOURCE} temp=${TEMP_C}C v=${VOLT_MV}mV i=${CURR_MA}mA batt_alert=${BATT_ALERT} temp_alert=${TEMP_ALERT}" >> "$GW_POWER_LOG"
        PREV_SIG="$CUR_SIG"
    fi
}

PREV_SIG=""
echo "gw_powerd: starting monitor on $GW_PSY_ROOT" >> "$GW_POWER_LOG"

while :; do
    poll_once
    [ "$GW_ONCE" = "1" ] && exit 0
    sleep "$GW_POWER_INTERVAL"
done
