# wpa_supplicant 2.11 asks for WPA version 3 with SAE, which cfg80211 of a 4.19
# kernel rejects ("Association request to the driver failed"). Without SAE,
# networks in WPA2/WPA3 transition mode are joined with WPA2.
do_configure:append:fresh() {
    sed -i 's/^CONFIG_SAE=y/# &/' wpa_supplicant/.config
}
