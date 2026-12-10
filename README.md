# Tolino Shine E606E0 Linux Port

Work-in-progress Linux 6.12 port (Debian userspace) for the Tolino Shine
(1st generation, E606E0) e-reader: NXP i.MX50, 256 MiB RAM, 6" ED060XG1
E Ink panel (1024×758).

## Current state

Working:

- Booting a custom Linux image from SD card (vendor U-Boot, legacy uImage
  with appended DTB), ext4 root filesystem, Debian/systemd
- **E Ink display**: i.MX50 EPDC + TPS65185 PMIC, `/dev/fb0` (8 bpp
  grayscale, portrait 758×1024), full and partial refreshes, waveform
  temperature from the PMIC thermistor
- Boot splash (INIT refresh + logo; frontlight on throughout), then a minimal e-ink UI
  ([`userspace/tolino-ui`](userspace/tolino-ui)): home screen, power menu
  (Suspend/Restart/Power off), frontlight slider (hold the frontlight
  button 3 s), status bar (clock, battery), "Sleeping" / "Powered off" /
  "Restarting" screens; the text console is kept off the panel
- E-ink navigation/music/call display for a Carlinkit CarPlay / Android
  Auto dongle (`tolino-carlink` + drive screen); display side tested with
  a demo, dongle test pending (needs a powered OTG cable)
- USB OTG port usable as host (role switch; over-current input disabled)
- Neonode zForce touchscreen, calibrated to the portrait screen
- s2idle suspend/resume, woken by the power button
- Power, Home and frontlight buttons
- Netronix c851 embedded controller: power-off/restart, RTC, PWM, battery
  voltage/capacity and charging status (Charging/Full/Discharging, USB online)
- Frontlight through the Linux backlight class
  (`/sys/class/backlight/tolino-frontlight`)
- Wi-Fi (Broadcom BCM43362, brcmfmac); the missing CLM blob warning is
  harmless (the 2014 firmware has its regulatory data built in)

Not done yet:

- Deep suspend (only s2idle so far)
- DRM/KMS driver, a full UI / reader application

## Repository layout

| Path | Content |
|---|---|
| `board/imx50-tolino-shine.dts` | Board device tree |
| `configs/tolino-shine-6.12.config` | Kernel configuration |
| `iterations/tolino-epd-working-20261207/` | **Current** kernel changes: `branch.diff` against v6.12.119, `commits.txt`, full copies of all changed files |
| `iterations/tolino-epd-m8c-dt-probe-20261204-172441/` | Older EPDC staging snapshot (history only, superseded) |
| `patches/` | NTX EC / battery / RTC / PWM sources and diff |
| `Documentation/project-status.md` | Full port documentation |
| `Documentation/epd-display.md` | E Ink display: driver, DT properties, waveform, findings |
| `Documentation/local-status.md` | Running status notes |
| `userspace/tolino-ui/` | Minimal e-ink UI framework, system overlay daemon, Carlinkit metadata client (C, static) |
| `scripts/` | SD card install (`backup-vendor.sh`, `build-kernel.sh`, `install-sdcard.sh`), deploy/push scripts, EPD test patterns, waveform extraction, splash generation |

## Installing on a new SD card

The Tolino boots from its internal microSD card. The vendor U-Boot, its
environment, the hwconfig and the E Ink waveform sit in the first 15 MiB
of that card; they are specific to each unit and proprietary, so they
are not in this repository. Save them from your own card first, then
build the kernel and write a new card (Debian/Ubuntu PC):

```sh
# 0. host tools
sudo apt install mmdebstrap qemu-user-static gcc-arm-linux-gnueabihf make \
    bc bison flex libssl-dev u-boot-tools python3 fdisk dosfstools e2fsprogs

# 1. vendor data from the running Tolino (ssh) - or from the original
#    card in a card reader: sudo scripts/backup-vendor.sh card /dev/sdX vendor
scripts/backup-vendor.sh ssh tolino vendor

# 2. kernel: Linux 6.12.119 from kernel.org + this port, waveform from step 1
scripts/build-kernel.sh vendor kernel [logo.png]

# 3. the card (all data on it is erased; asks before)
sudo scripts/install-sdcard.sh --vendor vendor --kernel kernel \
    --ssh-key ~/.ssh/id_ed25519.pub --wifi-ssid "My network" --wifi-psk "..." \
    /dev/sdX
```

The card gets the vendor area, a 128 MiB FAT boot partition (partition 2,
`uImage-wifi-module`, loaded by the vendor U-Boot) and an ext4 root with a
minimal Debian 13 armhf, systemd-networkd + wpa_supplicant, ssh, German
locale (`--lang en` for English), tolino-ui and tolino-carlink. The disk
ID is fixed to `fb46c881`, because the kernel boots `root=PARTUUID=fb46c881-01`.
Instead of `/dev/sdX` an image file name creates an image (`--size`,
default 4G). `install-sdcard.sh --help` lists all options.

Keep the `vendor` directory safe: without it the Tolino cannot boot from
a new card.

## Firmware not included

The E Ink waveform and the boot splash image are built into the kernel
(`CONFIG_EXTRA_FIRMWARE`) but are not published here:

- Waveform: extract it from your own device's eMMC with
  `scripts/extract-ntx-waveform.py` (NTX blob at offset `0x700000`) and
  install it as `imx/epdc_ED060XG1.fw` in `CONFIG_EXTRA_FIRMWARE_DIR`.
- Splash: `scripts/make-splash-pgm.py <image> imx/tolino-splash.pgm`.

## Using the display

```sh
echo gc16 > /sys/class/graphics/fb0/update   # full-screen refresh (also du, gc4, init, "wf <n>")
echo 0 > /sys/class/graphics/fb0/rotate      # landscape (default 3 = portrait)
echo 1 > /sys/class/vtconsole/vtcon1/bind    # put the text console back on the panel (debugging)
```
