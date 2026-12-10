# Current Tolino Shine Linux 6.12 status

Board:

- Tolino Shine E606E0
- PCBA ID 30
- i.MX50
- 256 MiB RAM
- UART console at 0x53fc0000

## Boot

- Vendor U-Boot 2009.08 retained.
- Linux 6.12 boots as a legacy uImage with appended DTB.
- Debian root is on `/dev/sda1` when mounted on the build PC.
- FAT boot partition is `/dev/sda2`.
- Linux root appears as `/dev/mmcblk0p1`.
- Kernel + appended DTB can also be pushed over ssh without removing the
  SD card: `TAG=cNN ./epdc-push.sh` then `ssh root@tolino reboot`
  (keeps the 2 newest `/boot/uImage-wifi-module.bak-*`).

## Working

- CPU, RAM, interrupts and timer
- UART console
- Internal SD/MMC
- ext4 root
- External microSD card detection
- I2C controllers
- Debian/systemd userspace
- Broadcom BCM43362 SDIO enumeration and Wi-Fi
- Neonode zForce touchscreen
- Power button: KEY_POWER
- Home button: KEY_HOME
- Frontlight button: KEY_BRIGHTNESS_CYCLE
- NTX EC (c851): power-off/restart, RTC, PWM, minimal battery
- Frontlight (backlight class `tolino-frontlight`)
- E-Ink display (i.MX50 EPDC + TPS65185): `/dev/fb0`, portrait 758x1024,
  boot splash, text console on tty1 (see below)

## Touchscreen

- I2C0 address 0x50
- IRQ GPIO5_15, active low/falling edge
- Reset GPIO5_26, active low
- Resolution 1024x758 (native landscape panel coordinates)
- Portrait mapping (fb0 FB_ROTATE_CCW): `touchscreen-swapped-x-y` only
  (portrait x = touch y, y = touch x); verified by corner taps
  2026-12-07 (top-left 58,111 / bottom-right 709,908). Axes 0..757 x 0..1023.

## E-Ink display (EPDC) - working (2026-12-07, image C24)

Panel: ED060XG1 (1024x758 native, landscape), driven by the i.MX50 EPDC
with the TPS65185 E Ink PMIC. Driver: `drivers/video/fbdev/mxc/mxc_epdc_fb.c`
(CAF 2.6.35 EPDC driver ported to 6.12, no PxP), regulators from
`drivers/mfd/tps65185-tolino.c`.

Verified on the device:
- Full-panel refresh, all `TOLINO-EPD-CHECKS.sh` patterns (V0-V4).
- Mode0 INIT 1.1 s, GC16 ~0.5 s, DU ~0.26 s; no BUS_ERROR, no timeouts.
- fb0 is 758x1024 portrait (DT `fsl,rotate = <3>`, FB_ROTATE_CCW),
  8bpp grayscale (0x00 black, 0xff white). Runtime rotation:
  `echo N > /sys/class/graphics/fb0/rotate`.
- Panel temperature read from the TPS65185 thermistor (TMST1/TMST_VALUE)
  at probe and on panel power-up (max. every 30 s) -> waveform
  temperature range (e.g. 25 C -> range 8).
- Boot: INIT refresh -> centered splash logo (C52: no separate white GC16)
  (`imx/tolino-splash.pgm`, built in) -> tty1 login once getty starts.
- Text console: fbcon draws are pushed as partial DU updates (40 ms
  coalescing), black text on white, font Terminus 16x32 (47x32 chars,
  `fbcon=font:TER16x32` in CONFIG_CMDLINE). fbcon cursor blinking is off
  via `/etc/tmpfiles.d/epd-fbcon.conf` on the device.
- Full-screen update trigger: `echo gc16 > /sys/class/graphics/fb0/update`.

Root causes found during bring-up (for reference):
1. Wrong waveform: the 2.6 MB `wBF3...` blob formerly used
   (`reference/android/metronome.wbf`, sha256 78a85edc...) is NOT the
   panel waveform; it was a pattern match in unpartitioned eMMC space
   (offset 0xbc4e9f) with no valid temperature table. The vendor U-Boot
   passes `waveform_p/waveform_sz=1121280`, i.e. the NTX blob at eMMC
   0x700000 (16-byte NTX header at 0x6ffff0, payload 1 121 199 bytes,
   6 modes, 14 temperature ranges 0..48 C, sha256 3e341da7...045d).
   It is built in as imx/epdc_ED060XG1.fw (also epdc.fw,
   epdc_tolino-epdc.fw). Old blob kept in
   current/firmware/imx-wrong-wBF3-backup/.
2. Update buffer format: BUF_PIXEL_FORMAT_P4N means one byte per pixel
   (4-bit value in bits 7:4), not two pixels per byte (vendor PxP writes
   GREY 8bpp into max_pix_size-byte buffers). The C13 packing was wrong
   and was reverted.
3. EPDC clock dividers (CCM EPDCPIX 0xA0 / EPDC_AXI 0xA8) are literal
   (rate = parent / field), not field+1: AXI had run at 267 MHz instead
   of 200 MHz. Now CLK_DIVIDER_ONE_BASED|ALLOW_ZERO, EPDCPIX bit 12 set.
4. Probe returned the positive jiffies value of
   wait_update_complete() -> driver core treated it as failure and freed
   devm regulators/IRQ under the registered fb (oops on first update).
5. Pinmux: EPDC_SDCE0 (pad 0x244) and BDR1 were not muxed (only the lower
   part of the panel refreshed). epdcgrp is now identical to the vendor
   mx50_rdp epdc_enable_pins table (26 pads, pad ctl 0x6, SDSHR 0xf6).
6. Console text was rendered as 0x55 gray; the DU waveform does not
   drive mid-gray targets, so console colors map to pure black/white.

Verified identical to the vendor kernel (no change needed): panel mode
E60XC5 entry (1024x758@85, pixclk 40 MHz, margins 12/76/4/5, hsync 12,
vsync 2, vscan_holdoff 4, sdoed 10/20, sdoez 10/20, gdclk_hp 524,
gdsp 25, gdoe 0, gdclk 19, num_ce 1) - selected by the vendor for hwconfig
DisplayResolution=1 - and all EPDC init registers (TCE_CTRL 0x00040002
for hwconfig DisplayBusWidth=0, SDCFG, GDCFG, POLARITY, FIFOCTRL).

Follow-ups done 2026-12-07 (C25-C32): 5 s boot "Flush updates timeout"
fixed (updates_active left set by the Mode0 init; splash now at 4.2 s),
debug output -> dev_dbg, `fbcon=noblink` kernel option (cursor blinking
off from boot), `update` attribute accepts du/direct/gc16/gc4/init and
`wf <n>`, waveform mode table verified on the panel (0 init, 1 DU,
2 GC16, 3 16-level (not GC4), 4 A2-type, 5 16-level), VCOM = PMIC
retained 0x0F8 = -2.48 V = value printed on the panel flex. Display
items open: none.

## Kernel release / module directory

Current builds report `6.12.119-dirty+` (CONFIG_LOCALVERSION="-dirty",
LOCALVERSION_AUTO off; setlocalversion appends `+` for the git tree).
`epdc-push.sh` / `epdc-deploy.sh` install the matching modules into
`/lib/modules/6.12.119-dirty+/`; brcmfmac etc. load from there. The old
`/lib/modules/6.12.119-dirty/` from earlier builds is still on the rootfs.

## Outstanding

- Suspend/resume
- (dropped) Status/charge LEDs: GPIO1_24/GPIO1_25 per vendor, active low;
  not needed, may not be fitted
- (dropped) Battery presence: battery is not removable

## Safety

- Keep suspend targets masked during bring-up.
- Keep a known-good uImage on the FAT partition.
- Do not toggle EPDC/TPS65185 GPIOs manually.
- Run offline e2fsck if ext4 errors recur.

## Hardware power-off verified

EC firmware `0xc851` is accepted as `NTXEC_VERSION_TOLINO_SHINE`.
Power-off/restart support is enabled for this version. (RTC and PWM
were enabled later and are verified, see below and "Frontlight support".)

Verified:

- NTX EC binds at I2C2 address 0x43.
- `systemctl poweroff` cleanly shuts down Linux.
- The EC removes hardware power.

### NTX EC battery registers verified

Read-only register diagnostics on EC firmware c851 succeeded:

- Battery register `0x41`: `0x03af` (raw decimal 943)
- Status register `0x60`: `0x0a04`
- Status bit `0x20` was clear.
- Hardware power-off remained functional.

The original vendor kernel contains a 13-entry raw ADC threshold table:

| Raw | Voltage |
|---:|---:|
| 767 | 3.0 V |
| 791 | 3.1 V |
| 812 | 3.2 V |
| 833 | 3.3 V |
| 852 | 3.4 V |
| 877 | 3.5 V |
| 903 | 3.6 V |
| 928 | 3.7 V |
| 950 | 3.8 V |
| 979 | 3.9 V |
| 993 | 4.0 V |
| 1019 | 4.1 V |
| 1023 | 4.2 V |

The live raw value 943 interpolates to approximately 3.768 V.
Using the vendor 3.4–4.1 V capacity range gives approximately 53%.

## Battery support verified

A minimal `ntxec-battery` power-supply driver is enabled for Netronix EC
firmware `0xc851`.

The driver:

- reads raw battery register `0x41`;
- masks the vendor status bit;
- interpolates voltage using the recovered 13-entry threshold table;
- maps 3.4 V to 0% and 4.1 V to 100%;
- exposes `present`, `voltage_now`, `capacity`, and `type`.

Verified live values:

- present: 1
- voltage_now: 3664000 µV
- capacity: 38%
- type: Battery

Hardware power-off remains functional.

## Charging status (2026-12-07)

Per vendor ntx_charge_status() for PCB E606E0: VBUS = GPIO4_19 low
(owned by usb-nop-xceiv; ntxec-battery reads it through the EC node's
`usb-phy` phandle and the PHY notifier), charging = EC reg 0x60 bit 3
clear (0x4804 charging, 0x4808 not charging/full). ntxec-battery STATUS:
Discharging / Charging / Full, polled every 10 s; `ntxec-usb` ONLINE.
Verified with cable plug/unplug. phy-generic now initialises its cached
VBUS state at probe (first unplug after a plugged boot was ignored).

## USB/VBUS charger-state limitation (historical, superseded above)

GPIO115 / GPIO4_19 is conclusively verified as active-low VBUS detect:

- unplugged: high
- plugged: low
- interrupt increments on cable transition

The GPIO is currently owned by the USB PHY. Linux exposes no extcon or
USB power-supply object for this signal. The USB controller exposes only
its role attribute, which may not represent cable power.

The battery driver therefore currently exposes only:

- present
- voltage_now
- capacity
- type

It intentionally does not expose charging/discharging status to avoid
requesting GPIO115 from a second consumer.

USB role was tested repeatedly with the cable connected and disconnected.
`ci_hdrc.0/role` always reported `gadget`, so it cannot be used as a
charger-online indication.

## Touchscreen connector incident

A temporary loss of zForce input during frontlight/PWM testing was traced
to the physical touchscreen connector. Reseating the connector restored
touch operation. The frontlight/PWM software changes were not the cause.

If zForce reports I2C header errors or disappears from the input list,
check and reseat the physical touchscreen connector before changing the
driver or DTS.

## Frontlight support

NTX EC PWM is enabled for firmware c851.

Frontlight power sequence:

- GPIO4_22: frontlight regulator, active high
- GPIO4_14: frontlight enable, active low
- PWM provider: NTX EC PWM channel 0
- period: 200000 ns
- backlight class device: `tolino-frontlight`

Boot behaviour (since C52): the light stays on through the whole boot.

- U-Boot switches the frontlight on ("turning on FL").
- ntxec no longer forces EC register 0xa3 off at probe.
- the rail regulator is regulator-boot-on (was boot-off).
- pwm-backlight starts at default-brightness-level 15 (full); tolino-ui
  then restores the user's saved level.
- brightness table contains duplicate zero levels at indices 0 and 1.
- systemd backlight-state restoration is masked.

Earlier (until C51) the light was forced off at EC probe with default level
0; the zero-state checks below date from then.
- verified zero state:
  - brightness 0
  - actual brightness 0
  - GPIO4_14 inactive high
  - GPIO4_22 inactive low
