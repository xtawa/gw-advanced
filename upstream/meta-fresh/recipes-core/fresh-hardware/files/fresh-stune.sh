#!/bin/sh
# schedtune is the kernel's boost controller (Android's /dev/stune; it has no
# uclamp): while a task of a group runs, schedutil asks for more than the load
# needs. Without it, schedutil settles at 270 MHz for a chain of small wakeups
# like a music player with PulseAudio, which then cannot keep up.
# A process joins with: echo $PID > /dev/stune/audio/cgroup.procs (its own
# user may do that).
S=/dev/stune
mkdir -p $S
mountpoint -q $S || mount -t cgroup -o nosuid,nodev,noexec,schedtune schedtune $S || exit 1
mkdir -p $S/audio
# percent of the capacity that is left: 20 is 570 MHz at a load of 270 MHz
echo 20 > $S/audio/schedtune.boost
chmod 0666 $S/audio/cgroup.procs
