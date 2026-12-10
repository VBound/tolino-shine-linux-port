# Tolino Shine E606E0 — Linux 6.12 Port Status

> **Project state:** hardware enablement in progress. The device boots a custom Linux 6.12 image from its SD card and has working input, Wi‑Fi, battery/RTC support, NTX embedded-controller support, a working frontlight through the NTX EC PWM block, and a working e-ink display (i.MX50 EPDC + TPS65185): portrait `/dev/fb0`, boot splash and a text console on tty1 (since 2026-12-07; details in [`epd-display.md`](epd-display.md)).
>
> This document consolidates the known state from the porting work as of **2026-12-04**, with the display sections updated on **2026-12-07**. It is intended to let a third party reproduce, inspect, continue, or review the work.

---

## 1. Scope and current milestone

This project ports a modern-ish Linux kernel (Linux **6.12.119**, locally marked `-dirty` while carrying board-specific changes) to the **Tolino Shine E606E0**, an i.MX50-based e-reader with an e-ink panel, Netronix embedded controller, Neonode zForce infrared touchscreen, Wi‑Fi, frontlight, physical keys, and battery/RTC functions.

### Confirmed working

- Booting a custom ARM `uImage` from the device SD card.
- Root filesystem on ext4 SD partition.
- Serial console configuration and known-good kernel command line.
- Wi‑Fi driver operation (with a non-fatal missing CLM-blob warning).
- Neonode zForce touchscreen.
- GPIO keys:
  - power;
  - Home;
  - frontlight button (`KEY_BRIGHTNESS_CYCLE`).
- Netronix **c851** embedded controller detection.
- NTX EC RTC (`/dev/rtc0`, `rtc0`).
- Minimal NTX EC battery power-supply driver.
- NTX EC PWM provider (`pwmchip2`).
- PWM backlight registered at `/sys/class/backlight/tolino-frontlight`.
- Frontlight brightness levels indexed `0` through `15`.
- Correct frontlight off-state rail/control GPIO sequencing after Linux has booted.
- E-ink display (ED060XG1, 1024×758 native) via the i.MX50 EPDC driver and the
  TPS65185 PMIC: full and partial refreshes, waveform loading, VCOM, panel
  temperature from the TPS65185 thermistor.
- `/dev/fb0`: 8 bpp grayscale, rotated to portrait 758×1024.
- Boot splash (INIT refresh + logo), then the `tolino-ui` home screen;
  the fbcon text console is kept off the panel (`fbcon=map:1`) and can be
  re-attached for debugging.
- Touch: zForce with packed state/id firmware, calibrated to the portrait
  screen.
- s2idle suspend/resume (power-button wake; display, touch, Wi-Fi resume).
- Panel VCOM driven through VCOM_CTRL during updates (deep blacks, no
  fading of untouched areas); splash and UI use waveform 3.
- UI text in Montserrat (anti-aliased), character-wise e-ink refresh of
  changed digits/text, language database with German (`lang/de.lang`).
- Power states verified on the UART (2026-12-09): power off really cuts
  power, reboot power-cycles through the EC, s2idle sleep wakes only on
  the power button; see "Power states" below.
- Minimal e-ink UI (`userspace/tolino-ui`): home screen with status bar
  (clock, battery), power menu (Suspend/Restart/Power off), frontlight
  slider, state screens for sleep / power off / restart.
- Carlinkit CPC200-CCPA client (`tolino-carlink`): navigation, music and
  call metadata from CarPlay / Android Auto on a drive screen (dongle
  test pending: needs a powered micro-USB OTG cable).
- USB OTG host mode through the ChipIdea role switch; usbmisc added with
  the unwired over-current input disabled; charging status read from the
  shared VBUS detect GPIO so it stays correct in host mode.

### Not yet completed / not yet validated

- DRM/KMS display driver (the current driver is a ported fbdev driver).
- A full UI, desktop environment, or e-reader application (only the minimal
  system overlay exists).
- Battery calibration (charging status is implemented; presence is not needed, the battery is not removable).
- Deep suspend (i.MX50 has only s2idle in this kernel).
- Persistent RTC behavior after battery removal (RTC reset after physical battery disconnection is expected).
- Root cause and timing classification of any remaining full-brightness flash before Linux takes over.

---

## 2. Hardware overview

| Component | Known implementation / state |
|---|---|
| Board | Tolino Shine E606E0 |
| SoC | NXP/Freescale i.MX50 |
| CPU architecture | ARM (32-bit) |
| RAM boot parameter | `mem=254M` |
| E-ink display | ED060XG1, 1024×758, i.MX50 EPDC + TPS65185 PMIC (I²C `0x68`); working |
| Touch | Neonode zForce infrared touchscreen, I²C address `0x50` |
| Embedded controller | Netronix EC, I²C address `0x43`, firmware/version `c851` |
| Frontlight PWM | NTX EC PWM, channel `0` |
| Frontlight rail control | SoC GPIO4_22 / legacy GPIO 118, active high |
| Frontlight enable | SoC GPIO4_14 / legacy GPIO 110, active low |
| Physical keys | Power, Home, frontlight cycle |
| RTC | NTX EC RTC, exposed as `rtc0` |
| Battery | NTX EC-backed power supply, minimal support currently |
| Wi‑Fi | Broadcom SDIO (`brcmfmac` family indicated in boot log) |
| Boot medium | Removable/internal SD card with ext4 root and VFAT boot partitions |

### Important physical-service note

A temporary touchscreen failure was traced to the **physical touchscreen connector**, not a kernel/DTS regression. Reseating the connector restored touch. If zForce input disappears or logs I²C header errors, inspect and reseat this connector before changing software.

---

## 3. Project workspace layout

The active development workspace on the Debian host is assumed to be:

```text
$HOME/tolino-kernel/
```

### Main paths

| Path | Purpose |
|---|---|
| `$HOME/tolino-kernel/linux-6.12` | Linux kernel source tree, modified for this board |
| `$HOME/tolino-kernel/build-6.12` | Out-of-tree ARM build output (`O=` directory) |
| `$HOME/tolino-kernel/current` | Current board source, artifacts, status, and preserved working copies |
| `$HOME/tolino-kernel/current/source/imx50-tolino-shine.dts` | Authoritative working board DTS source |
| `$HOME/tolino-kernel/current/build` | Board-local build artifacts such as generated DTB/zImage copies |
| `$HOME/tolino-kernel/current/images/uImage-wifi-module` | Current deployable kernel image |
| `$HOME/tolino-kernel/current/images/uImage-frontlight-working` | Preserved known-working frontlight image, if promoted/copied |
| `$HOME/tolino-kernel/current/source/drivers` | Preserved copies of modified/used kernel driver sources |
| `$HOME/tolino-kernel/current/STATUS.md` | Running project notes/status file |
| `$HOME/tolino-kernel/reference` | Extracted reference material, including Android GPIO observations |
| `$HOME/tolino-kernel/reference/android` | Android-era GPIO observations and other reference files |
| `$HOME/tolino-kernel/reference/android/vendor-kernel` | Vendor Android kernel reference tree, if present |
| `$HOME/tolino-kernel/logs` | Timestamped script/build/deploy logs |
| `$HOME/tolino-kernel/backup-before-*` | Timestamped source/config backups made before experiments |

### Kernel files currently relevant

| Kernel path | Purpose / local status |
|---|---|
| `drivers/mfd/ntxec.c` | NTX EC MFD core. Modified for c851 child devices and power off / restart through the EC; since C52 the frontlight stays on from U-Boot. |
| `drivers/pwm/pwm-ntxec.c` | NTX EC PWM provider driver; used as the PWM backend. |
| `drivers/power/supply/ntxec-battery.c` | Minimal c851 battery driver currently in use. |
| `drivers/rtc/rtc-ntxec.c` | NTX EC RTC driver currently in use. |
| `drivers/input/touchscreen/zforce_ts.c` | zForce touch driver; adds `neonode,packed-touch-state` (state bits 0-1, id bits 2-7) needed by this firmware. |
| `drivers/usb/chipidea/ci_hdrc_imx.c` | No charger notification without charger detection (removes "Unknown USB charger state" warnings on i.MX50). |
| `arch/arm/boot/dts/nxp/imx/imx50-pinfunc.h` | Pinmux symbols used to derive frontlight pin configuration. |
| `drivers/video/fbdev/mxc/mxc_epdc_fb.c` | i.MX50 EPDC framebuffer driver (CAF 2.6.35 driver ported to 6.12, no PxP). |
| `drivers/mfd/tps65185-tolino.c` | TPS65185 E Ink PMIC: DISPLAY/VCOM regulators. |
| `drivers/clk/imx/clk-imx5.c` | i.MX50 EPDC pixel/AXI clocks added. |

### Useful environment setup

```bash
export PROJECT="$HOME/tolino-kernel"
export CURRENT="$PROJECT/current"
export KERNEL_SRC="$PROJECT/linux-6.12"
export KERNEL_BUILD="$PROJECT/build-6.12"

export ARCH=arm
export CROSS_COMPILE=arm-linux-gnueabihf-

export DTS="$CURRENT/source/imx50-tolino-shine.dts"
export DTB="$CURRENT/build/imx50-tolino-shine.dtb"
export ZIMAGE="$CURRENT/build/zImage"
export APPENDED="$CURRENT/build/zImage-appended"
export UIMAGE="$CURRENT/images/uImage-wifi-module"

export TOLINO_HOST=root@tolino
```

---

## 4. Boot and image format

The device uses a U-Boot-style ARM `uImage` named:

```text
uImage-wifi-module
```

The build process appends the device tree blob to `zImage` and wraps the result with `mkimage`.

### Known-good kernel command line

The kernel configuration has been validated against this exact command line (`fbcon=font:TER16x32,noblink` added on 2026-12-07 for the e-ink console, requires `CONFIG_FONT_TER16x32=y`; `map:1` keeps fbcon off the panel so the UI owns it):

```text
console=ttymxc0,115200 root=PARTUUID=fb46c881-01 rootwait rw rootfstype=ext4 mem=254M cma=16M loglevel=7 fbcon=font:TER16x32,noblink,map:1
```

The relevant configuration setting is expected to be:

```text
CONFIG_CMDLINE_FORCE=y
CONFIG_CMDLINE="console=ttymxc0,115200 root=PARTUUID=fb46c881-01 rootwait rw rootfstype=ext4 mem=254M cma=16M loglevel=7 fbcon=font:TER16x32,noblink,map:1"
```

### Image creation

```bash
cp -a "$KERNEL_BUILD/arch/arm/boot/zImage" "$ZIMAGE"

dtc -I dts -O dtb -o "$DTB" "$DTS"

cat "$ZIMAGE" "$DTB" > "$APPENDED"

mkimage \
    -A arm \
    -O linux \
    -T kernel \
    -C none \
    -a 0x70008000 \
    -e 0x70008000 \
    -n 'Tolino 6.12 frontlight early-off' \
    -d "$APPENDED" \
    "$UIMAGE"

mkimage -l "$UIMAGE"
```

### SD card partition layout observed during deployment

| Device | Size (observed) | Filesystem | Use |
|---|---:|---|---|
| `/dev/sda1` | about 14.5 GiB | ext4 | Linux root filesystem |
| `/dev/sda2` | 128 MiB | FAT/VFAT | boot partition; contains `uImage-wifi-module` |

**Warning:** `/dev/sda` is only an example from the development host. Always confirm the target block device with `lsblk` before mounting or writing.

---

## 5. Build and deployment workflow

### Build kernel and modules

```bash
make -C "$KERNEL_SRC" \
    O="$KERNEL_BUILD" \
    ARCH=arm \
    CROSS_COMPILE=arm-linux-gnueabihf- \
    -j"$(nproc)" \
    zImage modules
```

### Install modules to the root partition

```bash
sudo mount /dev/sda1 /mnt/tolino-root

sudo make -C "$KERNEL_SRC" \
    O="$KERNEL_BUILD" \
    ARCH=arm \
    CROSS_COMPILE=arm-linux-gnueabihf- \
    INSTALL_MOD_PATH=/mnt/tolino-root \
    modules_install

sync
sudo umount /mnt/tolino-root
```

### Deploy the image to the boot partition

```bash
sudo mount /dev/sda2 /mnt/tolino-boot

sudo cp -f -v \
    "$UIMAGE" \
    /mnt/tolino-boot/uImage-wifi-module

sha256sum "$UIMAGE"
sudo sha256sum /mnt/tolino-boot/uImage-wifi-module

sync
sudo umount /mnt/tolino-boot
```

The two SHA-256 hashes must match.

### Clean shutdown before removing the SD card

Use a clean shutdown before physically removing the card:

```bash
ssh root@tolino 'sync; systemctl poweroff'
```

If the backlight is currently nonzero, set it off first:

```bash
ssh root@tolino '
echo 0 > /sys/class/backlight/tolino-frontlight/brightness
sync
systemctl poweroff
'
```

---

## 6. Device tree status

The active device tree source is:

```text
$HOME/tolino-kernel/current/source/imx50-tolino-shine.dts
```

The DTS is an expanded/standalone form and can produce multiple `dtc` warnings about literal phandles in older-style properties (clocks, DMA, GPIOs, interrupts). These warnings were already present in the existing board representation. They do not by themselves indicate a failed build.

### Relevant nodes

- `embedded-controller@43` — NTX EC I²C device
- `touchscreen@50` — Neonode zForce I²C touchscreen
- `gpio-keys` — physical buttons
- `frontlight-regulator` — fixed frontlight rail controlled through GPIO4_22
- `tolino-frontlight` — `pwm-backlight` consumer
- IOMUX pinctrl groups for frontlight enable and rail control

### Frontlight DTS design

The final working design is conceptually:

```dts
frontlight-regulator {
    compatible = "regulator-fixed";
    regulator-name = "tolino-frontlight-rail";
    regulator-min-microvolt = <3300000>;
    regulator-max-microvolt = <3300000>;
    /* GPIO4_22 / legacy GPIO118 */
    gpio = <... 0x16 0x00>;
    enable-active-high;
    regulator-boot-on;
};

tolino-frontlight {
    compatible = "pwm-backlight";
    /* NTX EC PWM provider phandle, channel 0, 200000 ns period */
    pwms = <EC_PHANDLE 0 0x30d40>;
    /* GPIO4_14 / legacy GPIO110 */
    enable-gpios = <... 0x0e 0x01>;
    power-supply = <FRONTLIGHT_REGULATOR_PHANDLE>;
    brightness-levels = <0 0 1 2 4 8 16 24 32 48 64 96 128 192 224 255>;
    default-brightness-level = <15>;
    status = "okay";
};
```

The actual active DTS uses explicit numeric phandles. At the time of the documented build, relevant values included:

```dts
frontlight enable pinctrl phandle: 0x30
frontlight rail pinctrl phandle:   0x31
frontlight regulator phandle:      0x32
NTX EC PWM provider phandle:       0x33
```

Do not hard-code these values into unrelated work without checking for conflicts in the current DTS. They were allocated based on the phandles present in that source revision.

### PWM provider correction

An early version used:

```dts
pwms = <0x00 0x00 0x30d40 0x00>;
```

That was incorrect because the PWM provider phandle was zero and the property had an extra argument. It caused:

```text
of_pwm_get(): can't parse "pwms" property
pwm-backlight ... unable to request PWM
```

The working form uses the NTX EC node’s phandle and exactly two PWM argument cells:

```dts
pwms = <EC_PHANDLE 0 0x30d40>;
```

The EC declares `#pwm-cells = <2>`, so the cells after the provider reference are channel and period.

---

## 7. Known GPIO and pinmux information

### Frontlight GPIOs (confirmed from Android behavior and working Linux test)

| Function | SoC GPIO | Legacy Linux GPIO number | i.MX50 pinmux source | Electrical semantics | Verified behavior |
|---|---:|---:|---|---|---|
| Frontlight enable | GPIO4_14 | GPIO110 | `MX50_PAD_ECSPI1_MISO__GPIO4_14` | **active low** | high = inactive/off; low = enable |
| Frontlight rail enable | GPIO4_22 | GPIO118 | `MX50_PAD_EPDC_VCOM1__GPIO4_22` | **active high** | low = rail off; high = rail on |

Pinmux definitions recorded from `imx50-pinfunc.h`:

```c
#define MX50_PAD_ECSPI1_MISO__GPIO4_14  0x0cc 0x378 0x000 0x1 0x0
#define MX50_PAD_EPDC_VCOM1__GPIO4_22    0x238 0x5d4 0x000 0x1 0x0
```

### Android GPIO evidence

Comparison of Android GPIO dumps while frontlight was off versus on established:

```text
GPIO110 / fl_en:
  off: input high
  on:  output low

GPIO118 / fl_r_en:
  off: output low
  on:  output high

GPIO147:
  off: input low
  on:  input high
```

GPIO147 changed as an observed side effect/state indicator but is **not currently used by the Linux frontlight driver**. Its exact function remains unconfirmed.

### Verified Linux steady-state off condition

At zero brightness the live debugfs GPIO state was:

```text
gpio-110 (...|enable              ) out hi ACTIVE LOW
gpio-118 (...|frontlight-regulator) out lo
```

Interpretation:

- GPIO110 is high, therefore the active-low frontlight-enable signal is inactive.
- GPIO118 is low, therefore the active-high frontlight power rail is disabled.

This is the desired safe off state.

### Other Android GPIO observations

The Android off/on comparison also showed unrelated lines, useful as board-reference context:

| Legacy GPIO | Observed label | Off → On observation |
|---:|---|---|
| 24 | `led_on` | output low → output high |
| 110 | `fl_en` | input high → output low |
| 118 | `fl_r_en` | output low → output high |
| 147 | unlabeled | input low → input high |

Only GPIO110 and GPIO118 are considered confirmed frontlight controls.

---

## 8. Input devices

### Touchscreen

| Property | Value |
|---|---|
| Device | Neonode zForce touchscreen |
| Bus | I²C |
| Address | `0x50` |
| Linux driver | `zforce-ts` / `zforce_ts.c` |
| Device-tree node | `touchscreen@50` |
| Typical input device | `/dev/input/event0` |
| Input name | `Neonode zForce touchscreen` |

Observed boot messages can include:

```text
zforce-ts 0-0050: supply vdd not found, using dummy regulator
zforce-ts 0-0050: error reading header: -6
```

The `error reading header: -6` message occurred during working boots as well and does not necessarily mean the touchscreen will fail. The driver subsequently registered the input device in observed logs.

If it fails completely, first check the physical connector. Reseating the connector restored touch after a temporary loss of input.

### Physical buttons

The board provides a `gpio-keys` input device. Confirmed functional logical key events are:

| Physical function | Linux key event |
|---|---|
| Power button | `KEY_POWER` |
| Home button | `KEY_HOME` |
| Frontlight button | `KEY_BRIGHTNESS_CYCLE` |

Typical input layout observed:

```text
/dev/input/event0  Neonode zForce touchscreen
/dev/input/event1  gpio-keys
```

The frontlight key should remain a generic standard key event. Do not add a board-specific kernel action for it; a future UI can map it to standard backlight sysfs control.

---

## 9. NTX embedded controller (c851)

### Device identity

| Property | Value |
|---|---|
| I²C address | `0x43` |
| Device-tree node | `embedded-controller@43` |
| Version/firmware detected | `c851` |
| Kernel MFD core | `drivers/mfd/ntxec.c` |

Observed boot log:

```text
ntxec 2-0043: Netronix embedded controller version c851 detected.
```

### c851 MFD children

The c851 configuration includes the following MFD child devices:

```c
static const struct mfd_cell ntxec_subdev_shine[] = {
    { .name = "ntxec-rtc" },
    { .name = "ntxec-battery" },
    { .name = "ntxec-pwm" },
};
```

These correspond to the working RTC, minimal battery, and PWM functions.

### Early frontlight safe-off patch (removed in C52)

Until C51 Linux switched the frontlight off early. Since C52 it stays on from
U-Boot through the whole boot: this write is gone, the rail regulator is
`regulator-boot-on` and `pwm-backlight` starts at level 15; `tolino-ui` then
restores the saved level. The old behaviour, for reference:

`drivers/mfd/ntxec.c` contained a board-specific c851 safe-off action. It writes zero to the EC’s PWM enable register before MFD child devices and consumers probe:

```c
#define NTXEC_REG_FRONTLIGHT_ENABLE  0xa3

/* c851 case, before child-device consumers probe */
res = regmap_write(ec->regmap,
                   NTXEC_REG_FRONTLIGHT_ENABLE,
                   ntxec_reg8(0));
if (res < 0)
    return dev_err_probe(ec->dev, res,
                         "failed to disable frontlight\n");
```

Purpose:

- prevent a bootloader/retained EC PWM state from surviving until the backlight driver is configured;
- force the EC PWM enable state off early in the Linux-side EC probe path.

Limitation:

- this executes only when Linux has reached the NTX EC I²C probe;
- it cannot prevent a flash that occurs entirely inside U-Boot or before Linux starts interacting with the EC.

### NTX EC PWM

The PWM driver is:

```text
drivers/pwm/pwm-ntxec.c
```

It registers as a PWM provider, observed as:

```text
/sys/class/pwm/pwmchip2
```

Typical sysfs path observed:

```text
/sys/class/pwm/pwmchip2 -> ../../devices/platform/soc/50000000.bus/53fec000.i2c/i2c-2/2-0043/ntxec-pwm/pwm/pwmchip2
```

The frontlight uses channel `0` and a period of `200000 ns` (`0x30d40`).

---

## 10. Frontlight/backlight implementation

### User-facing interface

```text
/sys/class/backlight/tolino-frontlight/
```

Important files:

```text
brightness
actual_brightness
max_brightness
bl_power
```

### Valid brightness range

```text
0 through 15
```

`max_brightness` is `15` because there are 16 entries in the DTS brightness table. The sysfs values are **indices**, not raw PWM duty values.

Writing `16` is expected to fail with:

```text
write error: Invalid argument
```

### Brightness mapping

| Sysfs index | PWM table value |
|---:|---:|
| 0 | 0 |
| 1 | 0 |
| 2 | 1 |
| 3 | 2 |
| 4 | 4 |
| 5 | 8 |
| 6 | 16 |
| 7 | 24 |
| 8 | 32 |
| 9 | 48 |
| 10 | 64 |
| 11 | 96 |
| 12 | 128 |
| 13 | 192 |
| 14 | 224 |
| 15 | 255 |

The duplicate zero entries at indexes `0` and `1` are intentional safety measures. If an unexpected default index of `1` is selected, the physical duty cycle remains zero.

### Manual tests performed

The following types of tests succeeded:

- set brightness `2`, wait, observe, return to `0`;
- set brightness `15`, wait, observe, return to `0`;
- verify `brightness` and `actual_brightness` report requested values;
- verify physical light turns off at `0`;
- verify GPIO110/118 return to the safe off state.

Example controlled test:

```bash
ssh root@tolino '
set -eu
BL=/sys/class/backlight/tolino-frontlight

echo 2 > "$BL/brightness"
sleep 3
cat "$BL/brightness"
cat "$BL/actual_brightness"

echo 0 > "$BL/brightness"
'
```

### systemd backlight restoration

At one point, the device appeared with `brightness=1` shortly after boot. To prevent user-space state restoration from selecting a nonzero index, the systemd restore unit for this backlight was masked in the target root filesystem:

```text
/etc/systemd/system/systemd-backlight@backlight:tolino-frontlight.service -> /dev/null
```

Any persisted systemd backlight state matching `tolino-frontlight` was removed from:

```text
/var/lib/systemd/backlight/
```

The duplicate-zero table additionally makes brightness index 1 physically off.

### Boot flash status

A boot-time sequence was observed where the light appeared at high brightness, then dimmed, then reached off. The final Linux steady state is known-good, but the precise origin of any early flash needs explicit classification with UART/serial timing.

Use this decision rule:

| Flash timing | Likely owner | Next area to investigate |
|---|---|---|
| Before `Starting kernel ...` | U-Boot / earlier firmware | Bootloader configuration or shutdown retention state |
| After kernel starts, before NTX EC c851 detection | Early kernel / pinctrl / regulator setup | Earlier kernel initialization / DTS sequencing |
| After NTX EC detection | NTX EC PWM/backlight consumers | MFD/PWM/backlight driver sequencing |
| No visible flash | Current mitigation likely adequate | Record/verify on repeated cold boots |

Do not claim the pre-Linux flash is solved until this timing test has been performed.

---

## 11. Battery and RTC

### RTC

| Property | Value |
|---|---|
| Driver | `rtc-ntxec` |
| MFD child | `ntxec-rtc` |
| Linux RTC | `rtc0` / `/dev/rtc0` |

Observed messages:

```text
ntxec-rtc ntxec-rtc: registered as rtc0
ntxec-rtc ntxec-rtc: setting system clock to ...
```

Query it with:

```bash
cat /sys/class/rtc/rtc0/date
cat /sys/class/rtc/rtc0/time
```

If the physical battery is disconnected, the RTC can reset to an old/default date (observed as 2012). This is expected because battery-backed retention power was removed and is not a software regression.

### Battery

| Property | Value |
|---|---|
| Driver | `ntxec-battery` |
| MFD child | `ntxec-battery` |
| Sysfs directory | `/sys/class/power_supply/ntxec-battery` |

Useful properties:

```bash
BAT=/sys/class/power_supply/ntxec-battery
for p in type present voltage_now capacity; do
    printf '%s=' "$p"
    cat "$BAT/$p" 2>&1 || true
done
```

Observed connected battery values included:

```text
present=1
voltage_now=3900000
capacity=71
```

`present` is always 1: the battery is not user-removable, so no absence detection is implemented.

Charging status (since 2026-12-07): `status` is `Charging`, `Full` or `Discharging`, following the vendor `ntx_charge_status()` for this board: external power = VBUS (GPIO4_19, active low, read through the USB PHY that owns the pin, via the EC node's `usb-phy` phandle), charging = EC register `0x60` bit 3 clear. A second supply `/sys/class/power_supply/ntxec-usb` reports `online`. The status is re-read every 10 s because the EC changes charging/full without an event.

### Power states (verified 2026-12-09, kernel C51)

| State | How | Result |
|---|---|---|
| Power off | `systemctl poweroff` / menu | EC register `0x50` = `0x0100`. The EC ignores the first request (CPU still running 4 s later); the handler repeats it every 1.4 s like the vendor `mc13892_power_off()`, and power is cut after the second request. Before, the kernel returned and halted with the SoC powered, draining the battery while the panel showed "Powered off". |
| Reboot | `systemctl reboot` / menu | EC register `0x90` = `0xff` power-cycles the board (U-Boot: `Boot Reason: [POR]`). It only works while all devices are still running, so it is sent from a reboot notifier at the start of the restart sequence. Sent after device shutdown it left the board stuck; the i.MX watchdog restart handler (internal reset only) also hung. 3/3 consecutive reboots OK. |
| Sleep | menu "Ruhezustand" / `tolino-ui --cmd suspend` | s2idle; the only wake event is the power button (gpio-keys, IRQ "Power Button"); display, touch and Wi-Fi resume. |
| Hibernate (suspend to disk) | — | not available (no swap / `/sys/power/disk`); "Ruhezustand" is s2idle. |

The I²C driver's bus-busy wait now also counts its polls in atomic mode:
with interrupts off (restart/power-off handlers) jiffies stand still and a
busy bus spun forever.

U-Boot (bootdelay 2) stops at its prompt `eBR-1A #` if any character
arrives on the UART during the countdown; with a USB-UART adapter attached
a reboot can therefore look like a hang. Type `boot` to continue.

Do not perform high-current or extended frontlight tests with the battery physically disconnected; USB-only rail behavior may differ.

---

## 12. Wi‑Fi and firmware notes

The Wi‑Fi stack reaches the Broadcom SDIO device and `brcmfmac` messages appear in boot logs.

Observed non-fatal warnings:

```text
platform regulatory.0: Direct firmware load for regulatory.db failed with error -2
cfg80211: failed to load regulatory.db
brcmfmac mmc2:0001:1: Direct firmware load for brcm/brcmfmac43362-sdio.clm_blob failed with error -2
```

These warnings do not necessarily prevent basic Wi‑Fi operation, but the proper regulatory database and board-specific CLM blob should eventually be installed for complete regulatory correctness.

---

## 13. Required kernel configuration

The following options were specifically checked during the successful frontlight work:

```text
CONFIG_ARM=y
CONFIG_ARCH_MXC=y
CONFIG_SOC_IMX50=y
CONFIG_OF=y
CONFIG_MMC_SDHCI_ESDHC_IMX=y
CONFIG_EXT4_FS=y
CONFIG_MFD_NTXEC=y
CONFIG_POWER_SUPPLY_NTXEC_BATTERY=y
CONFIG_RTC_CLASS=y
CONFIG_RTC_DRV_NTXEC=y
CONFIG_TOUCHSCREEN_ZFORCE=y
CONFIG_PWM=y
CONFIG_PWM_NTXEC=y
CONFIG_BACKLIGHT_CLASS_DEVICE=y
CONFIG_BACKLIGHT_PWM=y
CONFIG_REGULATOR=y
CONFIG_REGULATOR_FIXED_VOLTAGE=y
CONFIG_CMDLINE_FORCE=y
```

Additionally required for the e-ink display:

```text
CONFIG_FB=y
CONFIG_FB_MXC_EPDC_TOLINO=y
CONFIG_MFD_TPS65185_TOLINO=y
CONFIG_FRAMEBUFFER_CONSOLE=y
CONFIG_FONT_TER16x32=y
CONFIG_EXTRA_FIRMWARE="imx/epdc_ED060XG1.fw imx/epdc.fw imx/epdc_tolino-epdc.fw imx/tolino-splash.pgm"
```

The waveform must be built in (the root filesystem is not mounted yet when the
EPDC probes). Extract it from your own device with `scripts/extract-ntx-waveform.py`;
build the splash with `scripts/make-splash-pgm.py`. Neither file is published here.

For a current configuration check:

```bash
grep -E \
'CONFIG_(ARM|ARCH_MXC|SOC_IMX50|OF|MMC_SDHCI_ESDHC_IMX|EXT4_FS|MFD_NTXEC|POWER_SUPPLY_NTXEC_BATTERY|RTC_DRV_NTXEC|TOUCHSCREEN_ZFORCE|PWM|PWM_NTXEC|BACKLIGHT_CLASS_DEVICE|BACKLIGHT_PWM|REGULATOR_FIXED_VOLTAGE|CMDLINE_FORCE)=' \
"$KERNEL_BUILD/.config"
```

---

## 14. Diagnostics and verification commands

### General hardware status

```bash
ssh root@tolino '
dmesg | grep -iE "ntxec|pwm|backlight|regulator|battery|rtc|zforce|error|failed"
'
```

### Input devices

```bash
ssh root@tolino '
cat /proc/bus/input/devices
ls -l /dev/input/event*
'
```

Run `evtest` on-device to confirm touch and key events.

### Frontlight status

```bash
ssh root@tolino '
BL=/sys/class/backlight/tolino-frontlight
for p in brightness actual_brightness max_brightness bl_power; do
    echo -n "$p="
    cat "$BL/$p" 2>/dev/null || true
done
'
```

### GPIO status

```bash
ssh root@tolino '
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
cat /sys/kernel/debug/gpio | grep -E "gpio-110|gpio-118|gpio-147|frontlight|backlight" || true
'
```

Expected at zero brightness:

```text
gpio-110 (...|enable) out hi ACTIVE LOW
gpio-118 (...|frontlight-regulator) out lo
```

### PWM provider

```bash
ssh root@tolino '
find /sys/class/pwm -maxdepth 3 -printf "%y %p -> %l\n" 2>/dev/null || true
'
```

Expected NTX EC provider:

```text
pwmchip2 -> .../ntxec-pwm/.../pwmchip2
```

### Touch connector / zForce diagnosis

```bash
ssh root@tolino '
dmesg | grep -iE "zforce|touch|0-0050|irq|gpio|i2c" || true
ls -la /sys/bus/i2c/devices/0-0050 2>/dev/null || true
readlink -f /sys/bus/i2c/devices/0-0050/driver 2>/dev/null || true
'
```

If the device is missing or touch does not respond, inspect/reseat the physical connector before applying software changes.

---

## 15. Known problems, caveats, and lessons learned

### 15.1 Touch loss was physical

An apparent regression during frontlight testing was caused by the touchscreen connector. It was resolved by reseating the connector. Avoid attributing future zForce failures to unrelated DTS/driver changes before checking the hardware connection.

### 15.2 Frontlight PWM phandle must be valid

A null provider phandle causes the `pwm-backlight` probe to fail. The NTX EC must have a nonzero phandle and the `pwms` property must use it correctly.

### 15.3 Zero-brightness default alone was insufficient as a safety guarantee

The observed initial brightness index was once `1`. The final design uses:

1. a duplicate-zero brightness table entry at index 1;
2. an explicit default index of 0;
3. a systemd backlight-restore mask;
4. early Linux-side EC PWM disable;
5. physical rail cutoff through the fixed regulator.

### 15.4 `set -e` changes test behavior

A command such as:

```sh
set -e
echo 16 > /sys/class/backlight/tolino-frontlight/brightness
```

will end the shell when the intentionally invalid write returns `EINVAL`. This does not crash the device; it only terminates that shell/session.

### 15.5 The frontlight safe-off patch is not a bootloader fix

(Up to C51; the patch was removed in C52.) The c851 safe-off write occurs in Linux. It cannot affect behavior before Linux probes the EC. Classify a visible flash using UART boot timing before modifying the kernel further.

### 15.6 Android GPIO labels are evidence, not complete schematics

The Android GPIO dumps establish strong functional evidence for GPIO110/118. They do not substitute for a full schematic, and GPIO147’s role remains uncertain.

---

## 16. Display / EPDC status

**Working since 2026-12-07** (device image C24). Full details, DT properties and
root causes: [`epd-display.md`](epd-display.md). Summary:

- Panel ED060XG1 (1024×758 native). The panel mode equals the vendor kernel's
  `E60XC5` mode entry, which the vendor selects for hwconfig `DisplayResolution=1`.
  All EPDC init register values match the vendor kernel.
- Waveform: the Netronix blob at eMMC offset `0x700000` (NTX header at `0x6ffff0`),
  which is what the vendor U-Boot passes as `waveform_p`/`waveform_sz`. A 2.6 MB
  `wBF3…` blob found earlier by pattern search is **not** the panel waveform.
- Update buffers are 1 byte per pixel (`P4N` = 4-bit value in bits 7:4, not packed).
- EPDC CCM dividers are literal (`parent / field`).
- `EPDC_SDCE0` and `EPDC_BDR1` must be muxed (vendor `mx50_rdp` pad table).
- `/dev/fb0`: 8 bpp grayscale (0x00 black, 0xff white), portrait 758×1024 via
  DT `fsl,rotate = <3>`; full refresh: `echo gc16 > /sys/class/graphics/fb0/update`.
- Panel temperature from the TPS65185 thermistor selects the waveform temperature range.
- Boot: INIT → splash logo → tty1 login (fbcon, Terminus 16×32).

### Why a normal desktop should wait

X11/Wayland and ordinary framebuffer applications are not enough by themselves for
e-ink: updates should be waveform-aware. Avoid GNOME/KDE/composited desktop stacks
on this device: 256 MiB RAM and e-ink refresh characteristics make them a poor fit.

---

## 17. Recommended repository structure for publication

A public repository should not require a third party to infer state from terminal logs. A suggested layout:

```text
README.md
LICENSE
Documentation/
  hardware.md
  boot-and-deployment.md
  frontlight.md
  known-issues.md
  epdc-investigation.md
board/
  imx50-tolino-shine.dts
patches/
  0001-mfd-ntxec-c851-rtc-battery-pwm.patch
  0002-mfd-ntxec-c851-frontlight-safe-off.patch
  0003-power-supply-ntxec-battery-minimal-c851.patch
  0004-rtc-ntxec-c851.patch
configs/
  tolino-shine-6.12.config
scripts/
  build-image.sh
  deploy-sdcard.sh
  verify-target.sh
reference/
  android-gpio-frontlight-off.txt
  android-gpio-frontlight-on.txt
  README.md
```

### Publication recommendations

- Convert local in-place source edits into small, reviewable patches.
- Preserve reference Android GPIO dumps, but document their provenance.
- Do not publish proprietary firmware/waveform blobs unless redistribution rights are clear.
- Never put device-specific credentials, SSH keys, personal usernames, or absolute `/home/...` paths into scripts intended for publication.
- Require target SD device confirmation in deployment scripts.
- Keep a `KNOWN_GOOD.md` containing hashes, test date, kernel commit, configuration hash, and tested hardware functions.

---

## 18. Current acceptance checklist

### Verified

- [x] Kernel image boots.
- [x] Root filesystem mounts from SD.
- [x] NTX EC c851 is detected.
- [x] RTC registers as `rtc0`.
- [x] Battery power-supply device exists and supplies basic readings.
- [x] zForce touchscreen registers and functions after connector reseat.
- [x] Power/Home/frontlight keys work.
- [x] NTX EC PWM provider registers.
- [x] `tolino-frontlight` backlight device registers.
- [x] Brightness indexes 0–15 work.
- [x] Brightness 0 disables GPIO4_14 and GPIO4_22 in the expected direction.
- [x] Frontlight can be returned safely to off state.
- [x] Wi‑Fi subsystem initializes.
- [x] EPDC/TPS65185/panel support ported (`/dev/fb0`, portrait).
- [x] Waveform loading, VCOM and controlled full/partial updates validated.
- [x] Boot splash and fbcon text console on the e-ink panel.

### Outstanding

- [ ] Repeat cold-boot frontlight-flash test with serial timing and classify the flash owner.
- [ ] Validate RTC retention after battery is reconnected and time is set.
- [ ] Implement/test reliable battery presence detection.
- [ ] Investigate/clean up Wi‑Fi regulatory database and CLM blob warnings.
- [x] Map touch coordinates to the portrait display.
- [x] EPDC cleanup (debug output, boot flush timeout, cursor blink).
- [x] Charging status (EC reg 0x60 bit 3 + VBUS via the USB PHY).
- [ ] Suspend/resume.
- [ ] Add a minimal e-ink-aware UI/application stack.

---

## 19. Quick recovery notes

### Force the frontlight off

```bash
ssh root@tolino '
echo 0 > /sys/class/backlight/tolino-frontlight/brightness
cat /sys/class/backlight/tolino-frontlight/brightness
cat /sys/class/backlight/tolino-frontlight/actual_brightness
'
```

### Verify off GPIO state

```bash
ssh root@tolino '
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true
cat /sys/kernel/debug/gpio | grep -E "gpio-110|gpio-118|frontlight|backlight"
'
```

Expected:

```text
gpio-110 (...|enable) out hi ACTIVE LOW
gpio-118 (...|frontlight-regulator) out lo
```

### Restore from a timestamped backup

Backups were created under directories such as:

```text
$PROJECT/backup-before-frontlight-combined/<timestamp>/
$PROJECT/backup-before-frontlight-pwm-fix/<timestamp>/
$PROJECT/backup-before-frontlight-boot-flash-fix/<timestamp>/
```

Before restoring any backup, inspect its contents and confirm whether it predates or includes the required RTC, battery, PWM, and frontlight patches. Do not blindly restore an earlier snapshot that drops already validated support.

---

## 20. Contact between hardware facts and assumptions

The following are **confirmed by live testing**:

- EC identity c851 and its I²C address.
- zForce touch at I²C address `0x50`.
- GPIO110/118 frontlight polarity and Linux-controlled operation.
- Frontlight PWM operation via the NTX EC.
- Valid backlight sysfs range 0–15.
- Safe steady-state off GPIO levels.
- Touch connector reseat resolving the temporary touch failure.
- E-ink panel timing (= vendor `E60XC5` mode entry), waveform source (eMMC `0x700000`),
  EPDC pinmux and clocks, TPS65185 power sequencing; full-panel refreshes verified.
- VCOM −2.48 V (PMIC retained 0x0F8) equals the value printed on the panel flex cable.
- Waveform mode indices checked on the panel (see `epd-display.md`).
- Charging status: EC register 0x60 bit 3 and VBUS (GPIO4_19), verified by plugging/unplugging.

The following remain **inferred or pending verification**:

- Exact electrical/functional role of GPIO147.
- Exact source of any pre-Linux full-brightness frontlight flash.
- Battery physical-presence reporting semantics.
- Whether all Wi‑Fi regulatory/firmware files are correct for the device.

When extending this port, keep this distinction explicit in commit messages and documentation.
