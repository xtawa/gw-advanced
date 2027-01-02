# Samsung Galaxy Watch Ultra (SM-L705F) capacitive touch bezel IDC (PW5 v0.1.6)
# Reverse-engineered from live watch vendor_dlkm zinitix_ts_ztm730.ko & stock SM-L705F detent_bezel.idc:
#   - Device name: "detent_bezel" (/dev/input/event5); kernel driver boots with bezel:0 and requires
#     `echo "bezel_enable,1" > /sys/class/sec/tsp/cmd` (executed in gw_pw5_bootlog.sh) to emit events.
#   - Emits native 360-degree EV_REL REL_WHEEL (+1 CW, -1 CCW) + EV_ABS ABS_MISC (0x28), matching
#     Samsung One UI Watch rotary behavior (no semicircle touch hack).
#   - CursorScrollAccumulator::process passes raw REL_WHEEL sign unchanged; RotaryEncoderInputMapper::sync
#     emits AXIS_SCROLL = raw * device.scalingFactor (auto-negated at DISPLAY_ORIENTATION_180).
#   - Wear OS View scrolling moves DOWN when AXIS_SCROLL < 0 (config_verticalScrollFactor = 64dp),
#     so negative scalingFactor (-1.0) makes clockwise rotation scroll DOWN.
#   - Stock SM-L705F uses 30 detents per 2*pi rad => device.res = 4.774 counts/rad.
device.internal = 1
device.type = rotaryEncoder
device.res = 4.774
device.scalingFactor = -1.0
