#!/bin/sh
# Tolino Shine 1st gen (ED060XG1 LF, i.MX50 EPDC) - on-device verification script
# Companion to TOLINO-SHINE-EPD-PLAN.md in the kernel tree.
# The patterns assume stride == width, which only holds for the unrotated
# 1024x758 fb; the script switches fb0 to rotate=0 and restores it on exit.
#
# On the device, as root:
#   nano /root/epd-checks.sh        # paste this file, save (Ctrl-O, Ctrl-X)
#   sh /root/epd-checks.sh
#
# POSIX sh (dash) compatible. 8bpp grayscale fb: 0x00 = black, 0xFF = white
# (GRAYSCALE_8BIT, non-inverted). If the image looks inverted, swap the two
# values in the pattern helpers below.

set -u

FB=/dev/fb0
SYS=/sys/class/graphics/fb0
LOG=/tmp/epd-checks.log
# the "update" attr may live under the fb class dir or (older builds) under
# the platform device - find it once
UPD="$SYS/update"
[ -e "$UPD" ] || UPD=$(find /sys -name update -path '*epdc*' 2>/dev/null | head -n 1)
[ -n "$UPD" ] || UPD="$SYS/update"

: > "$LOG"
log() { echo "$*" | tee -a "$LOG"; }
pause() {
    printf '\n>>> %s\n    Watch the E Ink panel now, then press ENTER. ' "$1"
    read -r _ || true
    printf '\n' | tee -a "$LOG"
}

log "=== Tolino EPDC checks $(date) ==="

[ -e "$FB" ] || { log "ERROR: $FB not present - fb not registered (check DT: fsl,probe-only must be gone, dmesg for epdc probe)"; exit 1; }
log "update attr: $UPD"
[ -e "$UPD" ] || log "NOTE: no update attr found - will rely on deferred I/O (fb writes)"

# ---- unrotated geometry for the patterns, restore rotation on exit ----
ROT0=$(cat "$SYS/rotate" 2>/dev/null || echo 0)
if [ "$ROT0" != "0" ]; then
    echo 0 > "$SYS/rotate" && log "fb0 rotate $ROT0 -> 0 for the test patterns"
    trap 'echo "$ROT0" > "$SYS/rotate"; echo gc16 > "$UPD" 2>/dev/null' EXIT
fi

# ---- geometry from sysfs (fallback: ED060XG1 defaults 1024x758) ----
# modes lines look like "U:1024x758p-85" - strip everything but digits/x/-
W=1024; H=758; BPP=8
if [ -r "$SYS/modes" ]; then
    m=$(head -n 1 "$SYS/modes" | tr -cd '0-9xX-')
    w=${m%%[xX]*}; rest=${m#*[xX]}; h=${rest%%-*}
    case "$w$h" in ''|*[!0-9]*) ;; *) W=$w; H=$h ;; esac
fi
if [ -r "$SYS/bits_per_pixel" ]; then
    b=$(cat "$SYS/bits_per_pixel")
    case "$b" in ''|*[!0-9]*) ;; *) BPP=$b ;; esac
fi
log "fb0: ${W}x${H} bpp=$BPP virtual_size=$(cat "$SYS/virtual_size" 2>/dev/null) blank=$(cat "$SYS/blank" 2>/dev/null)"
[ "$BPP" = "8" ] || log "WARN: expected 8bpp grayscale, got bpp=$BPP - patterns assume 8bpp"
if [ -r "$SYS/blank" ] && [ "$(cat "$SYS/blank")" = "1" ]; then
    echo 0 > "$SYS/blank" 2>/dev/null && log "fb0 was blanked -> unblanked"
fi
PX=$((W * H))

# ---- write sanity check: 6.12 returns EINVAL on /dev/fb0 writes if the
# driver forgot .fb_write = fb_sys_write ----
if dd if=/dev/zero of="$FB" bs=1024 count=1 2>/dev/null; then
    log "fb write test: OK"
else
    log "ERROR: write to $FB failed (EINVAL) - kernel lacks .fb_write=fb_sys_write (needs C15+)"
fi

# ---- Phase 0: driver/waveform/regulator state ----
log "--- dmesg: epdc/waveform/tps65185 ---"
dmesg | grep -iE 'epdc|waveform|tps65185' | tail -40 | tee -a "$LOG"
log "--- waveform files in /lib/firmware/imx/ ---"
ls -l /lib/firmware/imx/ 2>/dev/null | grep -i epdc | tee -a "$LOG" \
    || log "(none found - expected imx/epdc_ED060XG1.fw or imx/epdc.fw)"

mountpoint -q /sys/kernel/debug 2>/dev/null || mount -t debugfs none /sys/kernel/debug 2>/dev/null
if [ -r /sys/kernel/debug/regulator/regulator_summary ]; then
    log "--- regulators (DISPLAY/VCOM, Phase 3) ---"
    grep -iE 'vcom|display|epd' /sys/kernel/debug/regulator/regulator_summary | tee -a "$LOG"
fi

# ---- pattern helpers (8bpp, 1 byte/pixel) ----
full_white()    { tr '\0' '\377' < /dev/zero | head -c "$PX" > "$FB"; }
full_black()    { head -c "$PX" /dev/zero > "$FB"; }
half_top_black() {                              # V0: top half black, bottom half white
    h=$((H / 2))
    { head -c $((W * h)) /dev/zero
      tr '\0' '\377' < /dev/zero | head -c $((W * (H - h))); } > "$FB"
}
stripes8() {                                    # V2: vertical stripes 4px black / 4px white
    { for i in $(seq $((W / 8))); do printf '\000\000\000\000\377\377\377\377'; done; } > /tmp/epd-row.bin
    { for r in $(seq "$H"); do cat /tmp/epd-row.bin; done; } > "$FB"
}
hlines() {                                      # V3: white lines at y=0, y=H/2, y=H-1
    mid=$((H / 2)); last=$((H - 1))
    { for r in $(seq 0 "$last"); do
        case $r in
            0|"$mid"|"$last") tr '\0' '\377' < /dev/zero | head -c "$W" ;;
            *)                head -c "$W" /dev/zero ;;
        esac
      done; } > "$FB"
}
update() {
    # $1 = waveform mode name; $2 = optional wait seconds (default: DU 4s, GC 15s)
    if [ -e "$UPD" ]; then
        if echo "$1" > "$UPD" 2>/dev/null; then
            log "triggered full-screen update via $UPD: $1"
        else
            log "WARN: could not write '$1' to $UPD"
        fi
    else
        log "no update attr - relying on deferred I/O after fb write ($1 requested)"
    fi
    sync
    case "$1" in
        direct) w=${2:-4} ;;
        *)      w=${2:-15} ;;   # GC16 full-screen on 1024x758 takes ~10s
    esac
    log "waiting ${w}s for the waveform to finish..."
    sleep "$w"
}

# ---- visual checks ----
log "--- V-quick: FULL WHITE via DU (fast, ~2 frames) - most diagnostic ---"
full_white
update direct
pause "V-quick: did the WHOLE panel go white with DU? (nothing/lower-part-only = data or timing path still broken)"

log "--- V0: top half black / bottom half white, GC16 full update ---"
half_top_black
update gc16
pause "V0: the WHOLE panel must refresh (top black, bottom white). Only the lower part changing = geometry/timing still broken."

log "--- V2: vertical 4px stripes, GC16 ---"
stripes8
update gc16
pause "V2: stripes must run cleanly top-to-bottom, full width (P4N packing OK). Bands/offsets = packing or region bug."

log "--- V3: white horizontal lines at y=0, y=$((H/2)), y=$((H-1)), GC16 ---"
hlines
update gc16
pause "V3: all three lines must be visible. Missing TOP line = Phase 2 timing (gdsp-offs/vscan-holdoff in DT)."

log "--- V4: flicker check - full white, full black (GC16), then DU ---"
full_white
update gc16
pause "V4a: full white in ONE clean GC16 transition (no flashing)."
full_black
update gc16
pause "V4b: full black in ONE clean GC16 transition. Flashing = waveform mode/VCOM (Phase 3)."
update direct
pause "V4c: DU (direct) - a single flash is expected and OK."

log "--- final dmesg tail ---"
dmesg | tail -25 | tee -a "$LOG"
log "=== done - full log in $LOG ==="
