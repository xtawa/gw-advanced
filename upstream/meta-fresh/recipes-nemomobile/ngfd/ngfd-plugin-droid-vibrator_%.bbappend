# The vibrator is /sys/class/timed_output/vibrator; the vendor's HAL is AIDL,
# which libhybris does not load. The plugin's native backend writes to sysfs
# (fresh-hardware makes it writable for the user).
EXTRA_OECMAKE:append:fresh = " -DNATIVE_VIBRATOR=ON"
DEPENDS:remove:fresh = "libhybris virtual/android-headers"
RDEPENDS:${PN}:append:fresh = " ngfd fresh-hardware"
