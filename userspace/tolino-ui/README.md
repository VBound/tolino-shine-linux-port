# tolino-ui and tolino-carlink

Minimal e-ink UI for the Tolino Shine (i.MX50 EPDC framebuffer, 758×1024
portrait, 8 bpp gray) and a metadata client for a Carlinkit CarPlay /
Android Auto dongle, so the Tolino works as an e-ink navigation, music
and call display.

## Framework (`ui.h`, `ui.c`, `ui_font.c`, `ui_image.c`, `lang.c`)

- `/dev/fb0` mapping, explicit e-ink updates (`MXCFB_SEND_UPDATE`):
  - DU only for live feedback (pressed button, slider drag)
  - waveform 3 (16 grays, deepest black on this panel) for everything
    else, always driving every pixel of the updated box
  - character-wise refresh (`ui_snap_take()` / `ui_update_changed()`):
    the area is compared with a snapshot taken before redrawing, and only
    the boxes of changed characters are refreshed: "300 m" -> "250 m"
    refreshes "25", a new minute only the changed clock digit. Used for
    the clock, battery, distance, manoeuvre/road text, music, call banner
    and the frontlight slider after a drag
  - screen changes: INIT then a full redraw; if the logo stays in place
    (boot splash -> home, home <-> state screens) one partial update that
    drives only the changed pixels, so the logo does not flash; closing a menu flashes the whole screen once
  - a full flash after 20 fast (DU) updates on the drive screen
- album art and icons: levels stretched and mid-tones spread for outdoor
  contrast
- text: Montserrat Medium / SemiBold (`fonts/`, SIL Open Font License,
  see `fonts/OFL.txt`), rendered anti-aliased with `stb_truetype.h`
  (public domain) and cached per glyph; digits have one common width so
  numbers do not shift. Terminus 16×32 (kernel `lib/fonts`) is the
  fallback for missing font files or glyphs. Fitting with "..", word wrap
- languages (`lang.c`, `lang/`): every visible text goes through
  `tr("English text")`, looked up in `lang/<code>.lang`
  (`English text = Übersetzung`); the language is the first word of
  `/etc/tolino-ui/language`, else `$LANG`, else English. A translation
  whose placeholders (`%d`, `%s`, `%H`, `%%`) differ from the English
  text is ignored. New language: copy `lang/template.lang` to
  `lang/<code>.lang` and fill in the right-hand sides. Included: German
  (`de.lang`)
- shapes: rectangles, frames, polygons, thick lines, discs, rings
- images: 8-bit PGM, plus PNG/JPEG through `stb_image.h` (Sean Barrett,
  public domain / MIT), scaled to a box
- overlays that save the screen area underneath and restore it on close
- widgets: button, slider
- input: gpio-keys and the zForce touchscreen via evdev, plus one extra
  file descriptor (notification socket); millisecond timeouts

## tolino-ui

| Input / event | Screen |
|---|---|
| boot | home screen (below); frontlight on at the last slider level (`/var/lib/tolino-ui/frontlight`, default 8 of 15) |
| phone connected via the dongle | drive screen (below) |
| Home button | drive screen → home screen → drive screen; on an open page: back to the home screen. 60 s without a touch: back to the drive screen |
| power button | menu: Suspend / Reboot / Power off / Cancel |
| frontlight button held ≥ 3 s | frontlight slider |
| tap outside, 20 s idle | close the power menu / slider |
| suspend | "Sleeping" screen; frontlight off; screen and light restored on wake |
| power off / reboot (menu or systemd) | "Powered off" / "Restarting" screen, left on the panel |
| `tolino-ui --cmd suspend\|reboot\|poweroff` | same as the menu entries (sent to the running UI over `/run/tolino-ui.sock`, root only) |

Home screen: logo centred (`/usr/local/share/tolino-ui/home-logo.pgm`,
not included), a cross of lines around it dividing four fields -
Navigation, Music, Telephony, Voice assistant - and a small Settings
button. A field shows a status line only while something is going on
(route: road, music: title, call: caller). Pages (`home.c`):

- Navigation: with a route the drive screen; connected without a route
  "Say the destination" and the phone's voice assistant; no phone: how
  to connect it (then on by itself)
- Music: cover, title, previous / play-pause / next
- Telephony: call state; Answer / Reject while ringing, Hang up during a
  call; otherwise the voice assistant (call by voice)
- Voice assistant: starts the phone's assistant
- Settings: phone and dongle state (Bluetooth name, firmware), "Connect
  phone" (steps to pair from the phone's Bluetooth settings) and "Saved
  devices" - the phones paired with the dongle; tapping one asks whether
  to forget it (the dongle drops the pairing)

The dongle has no Bluetooth scan, and the Tolino no Bluetooth: a phone is
always paired from the phone's side.

While the phone listens (assistant, call) a microphone symbol is shown in
the status bar.

The "Sleeping" and "Powered off" screens show a small L-shaped arrow up
to the power button (top edge, about 2 cm from the left corner) with a
note on how to wake / switch on.

Status bar (home and drive screen): connection label left, clock centre,
battery level and symbol right (bolt while charging); once a minute only
the changed characters are refreshed.

The logo stays at exactly the same pixels on the boot splash, the home
screen and the state screens (centred 240×240).

Drive screen:

- navigation: manoeuvre symbol (drawn for CarPlay; the phone's own icon
  for Android Auto), distance to the turn, instruction, road name,
  destination with remaining distance and arrival time (CarPlay only)
- music: cover, title, artist, album, app and play state
- calls: caller name and number (CarPlay; Android Auto sends neither,
  the call state comes from the dongle's audio commands) replace the
  music block, with Answer / Reject while ringing and Hang up during the
  call

Only changed characters are refreshed: a distance countdown redraws just
the digits that changed.

After power off / restart from the menu the UI draws nothing more, so the
final screen stays on the panel without power.

`tolino-ui --screen sleep|off|restart` draws a state screen and exits
(testing).

## PC build

`make host` builds both programs for a PC: the UI in an X11 window
(mouse = touch, `P` power, `L` frontlight, `H` home), all Tolino paths
below `~/.tolino-sim`, suspend / reboot / power off only simulated. A
Carlinkit dongle on a PC USB port works with `host/tolino-carlink`. See
[host/README.md](host/README.md).

## tolino-carlink

Talks to a Carlinkit CPC200-CCPA dongle (USB `1314:1520`/`1521`,
`08e4:01c0`) directly through usbfs (no libusb). The dongle handles the
phone side (wireless CarPlay and Android Auto, MFi, Bluetooth, Wi-Fi).

- puts the OTG port into host mode
  (`/sys/class/usb_role/ci_hdrc.0-role-switch/role`)
- dongle init: screen info, `Open`, box settings with `DashboardInfo` 5
  (media + route guidance), Android Auto work mode, `audioTransferOn`
  (sound stays with the phone / Bluetooth), heartbeat every 2 s
- video and audio messages are skipped without being stored; 13-byte
  audio commands are read (microphone start / stop, format)
- microphone: when the dongle asks for it (assistant, call), the command
  given with `-m` (or `$TOLINO_CARLINK_MIC`) is started and its output -
  raw s16le mono at the rate passed for `%d`, 16 kHz (8 kHz for
  narrowband calls) - is sent as AudioData in 20 ms frames; the PC build
  uses `parec`. The Tolino has no microphone of its own: something like
  `-m 'arecord -q -D <device> -t raw -f S16_LE -c 1 -r %d'` with a USB
  microphone (needs a hub next to the dongle)
- Android Auto sends no play state: it follows from how far
  `MediaSongPlayTime` moved between two reports, the play/pause button and
  calls; the UI extrapolates the position for the progress bar
- `--audio phone` (default): sound and microphone stay with the phone and
  its Bluetooth headset; `--audio host` uses the `-m` microphone
- paired phones from `BoxSettings` `DevList` and the paired list (0x12)
  to `/run/tolino-carlink/devices`; commands from tolino-ui over
  `/run/tolino-carlink/cmd.sock`: `connect`, `disconnect`, `forget <MAC>` (0x22),
  `playpause`, `next`, `prev`, `assistant`, `answer` (300), `hangup`
  (301, also rejects)
- `MediaData` (0x2a) subtypes: 1 media JSON, 2/3 cover JPEG/PNG, 100 call
  status, 200 navigation JSON (CarPlay `NaviManeuverType`, Android Auto
  `NaviOrderType` + turn side/angle), 201 Android Auto turn icon PNG
- state in `/run/tolino-carlink/state` (key=value), images next to it;
  a datagram to `/run/tolino-ui.sock` triggers the redraw
- `tolino-carlink -v` logs every message; `tolino-carlink --demo` plays a
  short CarPlay-style sequence (route, music, roundabout, call, arrival)
  through the same path, without a dongle

Hardware: the Tolino cannot supply VBUS. The dongle needs a micro-USB
OTG cable with a 5 V power input (which also charges the Tolino).

Protocol references: [lvalen91/CPC200-CCPA_resources](https://github.com/lvalen91/CPC200-CCPA_resources),
[rhysmorgan134/node-CarPlay](https://github.com/rhysmorgan134/node-CarPlay),
[lvalen91/carlink](https://github.com/lvalen91/carlink).
Tested with the dongle on a PC (Android Auto: route, music, covers,
forget, microphone, calls); on the Tolino not yet with a dongle (the powered
cable is pending), the display side with `--demo`.

`host/functest.sh` walks through every function of the PC build
interactively and writes a report.

`calib.c` is a 4-corner touch calibration check.

## Build and install

```sh
make                                  # arm-linux-gnueabihf-gcc, static
scp tolino-ui tolino-carlink root@tolino:/usr/local/bin/
ssh root@tolino mkdir -p /usr/local/share/tolino-ui/fonts /usr/local/share/tolino-ui/lang /etc/tolino-ui
scp fonts/*.ttf root@tolino:/usr/local/share/tolino-ui/fonts/
scp lang/*.lang root@tolino:/usr/local/share/tolino-ui/lang/
ssh root@tolino 'echo de > /etc/tolino-ui/language'   # or en, ...
scp tolino-ui.service tolino-carlink.service root@tolino:/etc/systemd/system/
ssh root@tolino systemctl enable --now tolino-ui tolino-carlink
```

Any 8-bit binary PGM (P5) works as the home logo. The kernel must run
with `fbcon=map:1` (or the console unbound) so fbcon does not draw over
the UI.
