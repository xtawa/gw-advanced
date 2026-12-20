FILESEXTRAPATHS:prepend := "${THISDIR}/libhybris:"

# Newer than meta-asteroid's: the Android 16 series has fixes that the
# Android 14 libraries of One UI 6 need too.
SRCREV:fresh = "7079712a42ea2754adf747e70c6cc75764c8596e"
SRC_URI:append:fresh = " \
    file://0001-hooks-hook-__ctype_get_mb_cur_max.patch;patchdir=.. \
    file://0002-Bridge-Android-13-system-library-symbols.patch;patchdir=.. \
    file://0003-linker-q-serve-__tls_get_addr-from-glibc-thread-stor.patch;patchdir=.. \
    file://0004-hwc2-ui-implement-the-compat-layers-in-process.patch;patchdir=.. \
"

# System libraries before the vendor's: the vendor has its own, older copies of
# some (libbinder.so), which the flat namespace of libhybris would pick.
EXTRA_OECONF:append:fresh = " --with-default-hybris-ld-library-path=/vendor/lib/egl:/vendor/lib/hw:/system/lib:/vendor/lib:/apex/com.android.runtime/lib/bionic"
