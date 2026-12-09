# tolino-ui and tolino-carlink on a PC

The same sources build for the PC (`-DTOLINO_HOST`): the UI draws into an
X11 window instead of the e-ink framebuffer, and every Tolino path (`/sys`,
`/run`, `/etc`, `/usr/local/share`, `/var/lib`) lives below `$TOLINO_SIM`
(default `~/.tolino-sim`). Suspend, reboot and power off are only
simulated; the PC itself is never touched.

```sh
make host                 # host/tolino-ui, host/tolino-carlink (needs libx11-dev)
./host/sim-setup.sh       # create ~/.tolino-sim (battery, frontlight, fonts, language)
./host/tolino-ui &        # window "Tolino Shine (simulated)"
./host/tolino-carlink --demo      # or with a real dongle, see below
```

## Controls

| Input | Tolino |
|---|---|
| mouse press / drag / release | touch |
| `P` | power button (menu; wakes from "Ruhezustand", switches on after "Ausschalten") |
| `L` held ≥ 3 s | frontlight button: slider |
| `H` | home button |
| `Q` / `Esc` / closing the window | quit |

## Simulated device state (`~/.tolino-sim`)

| File | Meaning |
|---|---|
| `sys/class/power_supply/ntxec-battery/capacity` | battery % (status bar, state screens) |
| `sys/class/power_supply/ntxec-battery/status` | `Discharging`, `Charging` or `Full` |
| `sys/class/backlight/tolino-frontlight/brightness` | frontlight level written by the UI |
| `etc/tolino-ui/language` | `de`, `en`, ... |
| `usr/local/share/tolino-ui/home-logo.pgm` | home logo (not part of the sources; `sim-setup.sh` copies `assets/home-logo.pgm` if present) |
| `run/tolino-carlink/` | state written by tolino-carlink |

The status bar rereads the battery files every minute.

## Options

- `TOLINO_SIM=/path` another simulated device
- `TOLINO_SIM_SCALE=0.6` window size (default: fits the screen height)
- `TOLINO_SIM_SHOW_UPDATES=1` outlines every e-ink update for a moment
  (red: full refresh of a box, blue: fast DU), so the character-wise
  refresh can be checked; full refreshes also flash like the panel
- `kill -USR1 $(pidof tolino-ui)` writes the screen to
  `~/.tolino-sim/screen.pgm`

## Real Carlinkit dongle

A PC port supplies VBUS, so the dongle works without the Tolino's OTG
Y-cable. Allow user access once:

```sh
sudo cp host/70-carlinkit.rules /etc/udev/rules.d/
sudo udevadm control --reload      # then re-plug the dongle
./host/tolino-carlink -v           # logs the protocol and all metadata
```

tolino-carlink finds the dongle in the PC's real `/sys/bus/usb`; only its
output (state file, cover, turn icon, UI notification) goes to the
simulated tree, where the running `host/tolino-ui` picks it up.
