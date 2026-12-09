#!/bin/sh
# Create the simulated Tolino file tree for the PC build (default
# ~/.tolino-sim, or $TOLINO_SIM): battery, frontlight, fonts, language,
# run directories. Safe to run again; existing values are kept.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
S=${TOLINO_SIM:-$HOME/.tolino-sim}

mkdir -p "$S/sys/class/power_supply/ntxec-battery" \
         "$S/sys/class/backlight/tolino-frontlight" \
         "$S/sys/class/usb_role/ci_hdrc.0-role-switch" \
         "$S/sys/power" "$S/run/tolino-carlink" "$S/var/lib/tolino-ui" \
         "$S/etc/tolino-ui" "$S/usr/local/share/tolino-ui/fonts" \
         "$S/usr/local/share/tolino-ui/lang"

init() { [ -e "$1" ] || printf '%s\n' "$2" > "$1"; }
B=$S/sys/class/power_supply/ntxec-battery
init "$B/capacity" 76
init "$B/status" Discharging
init "$B/voltage_now" 3930000
F=$S/sys/class/backlight/tolino-frontlight
init "$F/brightness" 0
init "$F/max_brightness" 15
init "$S/sys/class/usb_role/ci_hdrc.0-role-switch/role" device
init "$S/etc/tolino-ui/language" de

cp "$here"/fonts/*.ttf "$S/usr/local/share/tolino-ui/fonts/"
cp "$here"/lang/*.lang "$S/usr/local/share/tolino-ui/lang/"
# the home logo is not part of the sources: use a local one if present
for l in "$here/assets/home-logo.pgm" "$S/home-logo.pgm"; do
	[ -f "$l" ] && cp "$l" "$S/usr/local/share/tolino-ui/home-logo.pgm" && break
done
echo "simulated Tolino in $S"
