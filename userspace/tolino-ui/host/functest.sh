#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
#
# Interactive function test for the PC build (tolino-ui + tolino-carlink):
# walks through every function, checks what it can by itself (state file,
# logs) and asks whether each step worked. Writes a report with the log
# excerpts of failed steps.
#
# usage: host/functest.sh [--no-start] [--from N]
#   --no-start  use the running tolino-ui / tolino-carlink (logs then
#               incomplete); default: restart both with logging
#   --from N    start at step N (e.g. after an interruption)
set -u

here=$(cd "$(dirname "$0")/.." && pwd)
SIM=${TOLINO_SIM:-$HOME/.tolino-sim}
STATE=$SIM/run/tolino-carlink/state
DEVICES=$SIM/run/tolino-carlink/devices
OUT=$SIM/test
mkdir -p "$OUT"
REPORT=$OUT/report-$(date +%Y%m%d-%H%M%S).txt
UILOG=$OUT/ui.log
CLLOG=$OUT/carlink.log
start=1 from=1

while [ $# -gt 0 ]; do
	case $1 in
	--no-start) start=0 ;;
	--from) from=$2; shift ;;
	*) sed -n '3,13p' "$0" | sed 's/^# \{0,1\}//'; exit 1 ;;
	esac
	shift
done

# ---------------------------------------------------------------- helpers
B=$(tput bold 2>/dev/null) N=$(tput sgr0 2>/dev/null)
get() { [ -f "$STATE" ] && sed -n "s/^$1=//p" "$STATE" | head -1; }
ts() { date +%T; }
pass=0 fail=0 skip=0 n=0

# wait_for "what" timeout_s condition...: polls the condition every second
wait_for() {
	local what=$1 t=$2; shift 2
	printf '   waiting for: %s ' "$what"
	for ((i = 0; i < t; i++)); do
		if "$@" 2>/dev/null; then
			echo "- ${B}detected${N}"
			return 0
		fi
		printf '.'
		sleep 1
	done
	echo "- not detected within ${t} s"
	return 1
}

# step "title" "instructions" [timeout "what" condition...]
step() {
	local title=$1 text=$2 auto="" t0 ans note
	n=$((n + 1))
	[ "$n" -lt "$from" ] && return
	t0=$(ts)
	echo
	echo "${B}[$n] $title${N}"
	echo "$text" | fold -s -w 76 | sed 's/^/   /'
	if [ $# -gt 2 ]; then
		local t=$3 what=$4; shift 4
		read -r -p "   Press Enter when ready (s = skip) " ans </dev/tty
		if [ "$ans" = s ]; then
			skip=$((skip + 1)); echo "[$n] SKIP  $title" >> "$REPORT"; return
		fi
		if wait_for "$what" "$t" "$@"; then auto=" (auto: detected)"; else auto=" (auto: NOT detected)"; fi
	fi
	while :; do
		read -r -p "   Did it work? [y]es / [n]o / [s]kip: " ans </dev/tty
		case $ans in y|Y|j|J|n|N|s|S) break ;; esac
	done
	case $ans in
	y|Y|j|J)
		pass=$((pass + 1)); echo "[$n] OK    $title$auto" >> "$REPORT" ;;
	s|S)
		skip=$((skip + 1)); echo "[$n] SKIP  $title" >> "$REPORT" ;;
	*)
		fail=$((fail + 1))
		read -r -p "   What does not work? " note </dev/tty
		{
			echo "[$n] FAIL  $title$auto"
			echo "      note: $note"
			echo "      state: conn=$(get conn) dongle=$(get dongle) nav_active=$(get nav_active) title=$(get title) playing=$(get playing) call_state=$(get call_state)"
			echo "      tolino-carlink log since $t0:"
			awk -v t="$t0" '$1 >= t' "$CLLOG" 2>/dev/null | grep -av 'send 0x99' | tail -25 | sed 's/^/        /'
		} >> "$REPORT"
		;;
	esac
}

log_has() { awk -v t="$T0" '$1 >= t' "$CLLOG" | grep -aq "$1"; }
mark() { T0=$(ts); }	# log_has looks at lines after the last mark
is() { [ "$(get "$1")" = "$2" ]; }
not() { [ "$(get "$1")" != "$2" ] && [ -n "$(get "$1")" ]; }
gt0() { [ "$(get "$1")" -gt 0 ] 2>/dev/null; }

# ---------------------------------------------------------------- start
if [ "$start" = 1 ]; then
	echo "Restarting tolino-ui and tolino-carlink (logs in $OUT) ..."
	pkill -x tolino-ui; pkill -x tolino-carlink; sleep 1
	"$here/host/sim-setup.sh" >/dev/null 2>&1
	(cd "$here" && setsid ./host/tolino-ui > "$UILOG" 2>&1 &)
	(cd "$here" && setsid sh -c './host/tolino-carlink -v 2>&1 | while IFS= read -r l; do echo "$(date +%T) $l"; done' > "$CLLOG" &)
	sleep 3
fi
{
	echo "tolino-ui function test $(date '+%Y-%m-%d %H:%M')"
	echo "sim: $SIM"
	echo
} > "$REPORT"
echo "${B}Window 'Tolino Shine (simulated)':${N} mouse = touch, P = power button,"
echo "L (hold 3 s) = frontlight button, H = home button."
echo "Answer each step; a report is written to $REPORT"

# ---------------------------------------------------------------- A: basics
step "Home screen" \
"No phone connected: the home screen shows the logo, four fields (Navigation, Musik, Telefonie, Sprachassistent) divided by lines, a small 'Einstellungen' button, the clock and the battery level in the status bar."

step "Power menu" \
"Press P. A menu 'Ein/Aus' with Ruhezustand / Neu starten / Ausschalten / Abbrechen appears. Tap 'Abbrechen': the menu closes and the screen is as before."

mark
step "Frontlight slider" \
"Hold L for 3 s: the frontlight slider opens. Drag it to another level (the label 'Stufe x / 15' follows), then tap 'Schließen'." \
5 "slider closed, level saved" test -f "$SIM/var/lib/tolino-ui/frontlight"

step "Sleep (Ruhezustand)" \
"Press P, tap 'Ruhezustand'. The sleep screen shows 'Ruhezustand', the time, the battery and a small L-shaped arrow at the top left with 'Ein/Aus-Taste - zum Aufwecken drücken'. Press P: the previous screen comes back."

step "Restart (simulated)" \
"Press P, tap 'Neu starten'. The 'Neustart' screen appears and after about 3 s the home screen comes back."

step "Power off (simulated)" \
"Press P, tap 'Ausschalten'. The 'Ausgeschaltet' screen shows the arrow with 'zum Einschalten drücken'. Press P: the home screen comes back."

# ---------------------------------------------------------------- B: dongle
step "Dongle detected" \
"Plug the Carlinkit dongle into the PC (if it is not already). It is detected within about 30 s." \
60 "dongle opened" is dongle 1

step "Settings page" \
"If the drive screen is shown, press H first (home screen with the logo). Tap the small 'Einstellungen' button. It shows 'Telefon: Nicht verbunden' (or your phone), 'Carlinkit-Dongle: Verbunden' with the Bluetooth name (e.g. CarPlay-xxxx) and firmware, and the buttons 'Telefon verbinden', 'Gespeicherte Geräte', 'Zurück'."

step "Saved devices" \
"Tap 'Gespeicherte Geräte': the phones paired with the dongle are listed with type (Android Auto / CarPlay). Tap one: a confirmation 'vergessen?' appears - tap 'Abbrechen' (do NOT forget it). Then 'Zurück'." \
5 "a paired phone in the list" test -s "$DEVICES"

step "Connect the phone" \
"Tap 'Telefon verbinden': three steps explain how to connect from the phone and 'Warte auf das Telefon ...' is shown. Now connect: on the phone open Bluetooth, choose the dongle, allow Android Auto / CarPlay (or just wait if it reconnects by itself). The page should then say 'Verbunden: <phone>'." \
150 "phone connected" not conn none

step "Drive screen" \
"Tap 'Zurück', then press H: instead of the home screen the drive screen is shown (it also comes by itself when the phone connects while the home screen is idle): status bar 'Android Auto' / 'CarPlay', navigation area ('Keine Route' or the route) and the music area."

# ---------------------------------------------------------------- C: music
step "Music info and cover" \
"Start music on the phone. Title, artist, album, app name and the album cover appear in the lower part of the drive screen." \
60 "track title" test -n "$(get title)"

mark
step "Music control: play / pause" \
"Press H (home screen), tap 'Musik'. Tap the middle button: the music pauses on the phone and the page says 'Pausiert'; tap again: it plays and says 'Wiedergabe'." \
60 "command sent" log_has "command from the UI: playpause"

mark
step "Music control: next / previous" \
"Tap the right button: the next track plays and title and cover change. Tap the left button: the track restarts / the previous one plays. Also pause/play on the phone itself: within a few seconds the page follows ('Pausiert' / 'Wiedergabe')." \
60 "command sent" log_has "command from the UI: next"

step "Play state on the drive screen" \
"Tap 'Zurück' and press H (drive screen). Bottom left on the drive screen: the play / pause symbol matches what the phone does (after using the buttons)."

# ---------------------------------------------------------------- D: navigation
step "Navigation without a route: destination prompt" \
"Make sure no route is running on the phone. Press H, tap 'Navigation': the page 'Ziel ansagen' opens, the phone's voice assistant starts listening and a microphone symbol appears in the status bar (next to the battery)." \
30 "microphone on" log_has "microphone on"

step "Say the destination" \
"Say a destination into the PC microphone, e.g. 'Navigiere zum Bahnhof'. The microphone symbol goes away when the phone stops listening. When the phone starts the route, the menu closes by itself and the drive screen shows the route." \
90 "route running" is nav_active 1

step "Route display" \
"Drive screen: the manoeuvre arrow (Android Auto's own icon, black on white), the distance in big digits, the instruction (e.g. 'Rechts abbiegen') and the road name. If the phone shows a destination / arrival time, it appears in the line below."

step "Distance updates" \
"Wait (or move with the phone): the distance changes; only the digits are redrawn, the rest of the screen stays calm."

step "Navigation from the menu while a route runs" \
"Press H (home screen), tap 'Navigation': the drive screen with the route is shown."

step "Route ends" \
"Stop the route on the phone. The navigation area shows 'Keine Route' again." \
60 "route stopped" is nav_active 0

# ---------------------------------------------------------------- E: telephony
mark
step "Voice assistant (Telefonie page)" \
"Press H (home screen), tap 'Sprachassistent': the microphone symbol appears. Say into the PC microphone e.g. 'Rufe <name> an' or 'Wie wird das Wetter?' and check the phone reacts (or cancel on the phone)." \
30 "microphone on" log_has "microphone on"

step "Call display" \
"Have someone call the phone. The drive screen shows 'Eingehender Anruf' (with name and number on CarPlay) and the buttons 'Annehmen' / 'Ablehnen' instead of the music. Tap 'Annehmen': the call is answered, 'Im Gespräch' and 'Auflegen' are shown. Tap 'Auflegen': the call ends and the music returns. Repeat with 'Ablehnen' and from the Telefonie page (H, 'Telefonie')." \
120 "call detected" gt0 call_state

# ---------------------------------------------------------------- F: menus
step "Home key" \
"On the drive screen press H: the home screen with the logo and the four fields appears (status lines for music / route / call). H again: back to the drive screen. Open a page (e.g. Musik) and press H: back to the home screen."

step "Back to the drive screen by itself" \
"Press H (home screen) and do nothing: after 60 s the drive screen comes back by itself. Same with an open page."

step "Phone disconnects" \
"Switch off Bluetooth on the phone (or move it away). After a short time the home screen with the four fields comes back; under 'Einstellungen' the dongle is still shown as connected." \
120 "phone disconnected" is conn none

step "Home screen fields" \
"Tap each field once: Navigation (connection instructions, since no phone), Musik, Telefonie, Sprachassistent (instructions) and 'Einstellungen'; 'Zurück' always returns to the home screen."

step "Phone reconnects" \
"Switch Bluetooth on again. The phone reconnects by itself and the drive screen appears." \
150 "phone connected" not conn none

# ---------------------------------------------------------------- report
{
	echo
	echo "result: $pass ok, $fail failed, $skip skipped"
} >> "$REPORT"
echo
echo "${B}Done: $pass ok, $fail failed, $skip skipped.${N}"
echo "Report: $REPORT"
