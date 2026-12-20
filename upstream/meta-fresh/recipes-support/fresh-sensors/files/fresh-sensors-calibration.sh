#!/bin/sh
# Waits for the sensor hub and has the driver send it the factory calibration
# (accelerometer, gyroscope, barometer, heart rate), as Samsung's HAL does.
S=/sys/class/sensors/ssp_sensor

# The hub boots some 5 s after the kernel; until then the state is a constant.
i=0
while [ "$(cat $S/mcu_sensorstate)" = 261887 ] && [ $i -lt 30 ]; do
    sleep 1
    i=$((i + 1))
done
state=$(cat $S/mcu_sensorstate)
case $state in
0 | 261887)
    echo "the sensor hub did not start ($state)"
    exit 1
    ;;
esac

efs=$(grep -lx PARTNAME=efs /sys/class/block/*/uevent)
efs=${efs%/uevent}
mount -t ext4 -o ro,noload /dev/${efs##*/} /efs || exit 1
if [ ! -d /efs/FactoryApp ]; then
    echo "no factory calibration"
    exit 0
fi
echo 1 > $S/set_cal_data
