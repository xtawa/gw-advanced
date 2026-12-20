# connman asks for SAE on every passphrase network, which wpa_supplicant is
# built without (see wpa-supplicant_%.bbappend).
do_configure:prepend:fresh() {
    sed -i 's/"SAE WPA-PSK WPA-PSK-SHA256"/"WPA-PSK"/' ${S}/gsupplicant/supplicant.c
    grep -q 'key_mgmt = "WPA-PSK";' ${S}/gsupplicant/supplicant.c
}
