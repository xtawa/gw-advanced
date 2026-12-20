#!/bin/sh
# Every 20 s: the journal, the kernel log and the state to /cache/asteroid,
# readable from One UI. Without the messages of the sensor hub, which are heart
# rates and steps; the same is in fresh-recorder.c.
D=/cache/asteroid
mkdir -p $D
while :; do
    journalctl -b -o short-monotonic --no-pager 2>/dev/null | tail -c 3000000 > $D/journal.new && mv $D/journal.new $D/journal.txt
    dmesg | grep -avE 'nanohub: : |\[SSP\].* [-:] -?[0-9]+, -?[0-9]+' | tail -c 1000000 > $D/dmesg.txt
    { cat /proc/uptime; ip -br addr; systemctl list-units --failed --no-legend --plain; } > $D/state.txt 2>&1
    sync
    sleep 20
done
