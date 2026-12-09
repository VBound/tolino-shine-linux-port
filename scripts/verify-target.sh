#!/usr/bin/env bash
set -Eeuo pipefail

HOST="${1:-root@tolino}"

ssh "$HOST" '
set -u

echo "=== Kernel ==="
uname -a

echo
echo "=== Relevant kernel log ==="
dmesg | grep -iE "ntxec|pwm|backlight|regulator|battery|rtc|zforce|error|failed" || true

echo
echo "=== Input devices ==="
cat /proc/bus/input/devices || true

echo
echo "=== PWM ==="
find /sys/class/pwm -maxdepth 3 -printf "%y %p -> %l\n" 2>/dev/null || true

echo
echo "=== Backlight ==="
BL=/sys/class/backlight/tolino-frontlight
for p in brightness actual_brightness max_brightness bl_power; do
    [ -r "$BL/$p" ] || continue
    printf "%s=" "$p"
    cat "$BL/$p"
done

echo
echo "=== GPIO ==="
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
cat /sys/kernel/debug/gpio 2>/dev/null |
grep -E "gpio-110|gpio-118|gpio-147|frontlight|backlight" || true

echo
echo "=== Battery ==="
BAT=/sys/class/power_supply/ntxec-battery
for p in type present voltage_now capacity; do
    [ -r "$BAT/$p" ] || continue
    printf "%s=" "$p"
    cat "$BAT/$p"
done

echo
echo "=== RTC ==="
cat /sys/class/rtc/rtc0/date 2>/dev/null || true
cat /sys/class/rtc/rtc0/time 2>/dev/null || true

echo
echo "=== Display / EPDC ==="
ls -la /dev/fb* /dev/dri/* 2>/dev/null || true
cat /proc/fb 2>/dev/null || true
dmesg | grep -iE "epdc|eink|e-ink|mxc.*fb|mxcfb|framebuffer|fb0|drm|display|panel|tps65185|waveform|vcom" || true
'
