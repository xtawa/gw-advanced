# Samsung Galaxy Watch Ultra (SM-L705F) capacitive touch bezel IDC (PW3 v0.3)
# Reverse-engineered from live watch vendor_dlkm zinitix_ts_ztm730.ko & PW3 libinputflinger.so:
#   - Device name: "detent_bezel" (/dev/input/event5), enabled automatically by ztm730_input_open -> ztm730_bezel_open
#   - Emits EV_REL REL_WHEEL (+1 CW, -1 CCW) + EV_ABS ABS_MISC (0x28)
#   - CursorScrollAccumulator::process passes raw REL_WHEEL sign unchanged; RotaryEncoderInputMapper::sync
#     emits AXIS_SCROLL = raw * device.scalingFactor (auto-negated at DISPLAY_ORIENTATION_180).
#   - Wear OS View scrolling moves DOWN when AXIS_SCROLL < 0 (config_verticalScrollFactor = 64dp),
#     so negative scalingFactor (-1.0) makes clockwise rotation scroll DOWN (~64dp per 15-deg detent).
#   - 24 detents per 2*pi rad => device.res = 3.82 counts/rad.
device.internal = 1
device.type = rotaryEncoder
device.res = 3.82
device.scalingFactor = -1.0
