#!/bin/sh
# The logs on /cache have no messages of the sensor hub: fresh-recorder with a
# pipe for a kernel log, and the filter of fresh-guard.sh. Needs a C compiler.
set -eu
files=$(cd "$(dirname "$0")/../files" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/secret" <<'L'
nanohub: : report_scontext_data (13) - 1, 1, 70, 0, 0, 1, 0, 16, 39, 0, 0, 3, 71 
nanohub: : ssp_sensorhub_write (2) - 55, 70 
nanohub: : report_scontext_big_data (300) - 1, 1, 46, 3, ..., 71, 
[SSP]: parse_dataframe - 1, 70, -3, 71 (4)
[SSP] 20 : 71, 845, 12 (1000ms)
L
cat > "$tmp/plain" <<'L'
nanohub-ipc 12a30000.contexthub: get chub irq_pin:37
[SSP]: ssp_enable_irq, reset - done (0)
[SSP]: report_wakeup_info - 19
PM: suspend exit 2026-11-23 04:30:23.398822038 UTC
usb 1-1: new device, 71, 72
L
mkfifo "$tmp/kmsg"
"${CC:-cc}" -Wall -Wextra -Werror -DKMSG="\"$tmp/kmsg\"" -o "$tmp/recorder" "$files/fresh-recorder.c"
exec 3<>"$tmp/kmsg" # a writer, so that the pipe does not end
"$tmp/recorder" "$tmp/out" &
pid=$!
n=0
while read -r line; do
    n=$((n + 1))
    printf '6,%d,%d,-;%s\n' $n $n "$line" >&3
    sleep 0.1
done <<L
$(cat "$tmp/secret" "$tmp/plain")
audit: type=1400
L
sleep 0.3
kill $pid
[ "$(sed 's/^[^;]*;//' "$tmp/out")" = "$(cat "$tmp/plain")" ] && echo "recorder: OK"

filter=$(sed -n "s/.*grep -avE '\(.*\)' | tail.*/\1/p" "$files/fresh-guard.sh")
[ "$(cat "$tmp/secret" "$tmp/plain" | grep -avE "$filter")" = "$(cat "$tmp/plain")" ] && echo "guard: OK"
