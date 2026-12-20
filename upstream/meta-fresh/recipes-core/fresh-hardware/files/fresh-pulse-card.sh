#!/bin/sh
# Restarts PulseAudio if it is running without the sound card: it opened the HAL
# before the card was there. A second open in the same process crashes the HAL.
systemctl --user --quiet is-active pulseaudio.service || exit 0
cards=$(pactl list short cards) || exit 1
case $cards in
*droid_card*) ;;
*) systemctl --user try-restart pulseaudio.service ;;
esac
