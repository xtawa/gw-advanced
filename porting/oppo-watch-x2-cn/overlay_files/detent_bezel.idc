# Input Device Configuration for SM-L705F Galaxy Watch Ultra virtual touch bezel
# Kernel driver: zinitix_ts_ztm730.ko registers input device "detent_bezel"
# emitting EV_REL REL_WHEEL events (24 detents/rev -> 24 / (2*pi) ~= 3.82 counts/rad).
# OWW251 libinputreader RotaryEncoderInputMapper + ColorOS oplus.wear.support.crown
# consumes SOURCE_ROTARY_ENCODER / AXIS_SCROLL directly.
device.internal = 1
device.type = rotaryEncoder
device.res = 3.82
device.scalingFactor = -1.0
