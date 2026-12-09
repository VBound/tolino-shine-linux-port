# Tolino Shine 1st gen (i.MX50) — E Ink display status

**State (2026-12-07): working.** Full-panel refreshes, portrait framebuffer,
boot splash and a text console on tty1. This file replaces the earlier fix
plan, whose hypotheses (packed P4N buffers, E60XC5 being "a different
panel", the `wBF3` waveform blob) turned out to be wrong; see "Findings".

## Components

| Part | Where |
|---|---|
| EPDC fb driver (CAF 2.6.35, ported, no PxP) | `drivers/video/fbdev/mxc/mxc_epdc_fb.c` |
| TPS65185 PMIC (DISPLAY/VCOM regulators) | `drivers/mfd/tps65185-tolino.c` |
| EPDC clocks (CCM EPDCPIX/EPDC_AXI) | `drivers/clk/imx/clk-imx5.c` |
| Board DT (`epdc@41010000`, `epdcgrp`, `tps65185@68`) | `arch/arm/boot/dts/nxp/imx/imx50-tolino-shine.dts` |
| On-device test patterns | `TOLINO-EPD-CHECKS.sh` |

Built-in firmware (`CONFIG_EXTRA_FIRMWARE`, not part of this tree):
`imx/epdc_ED060XG1.fw` (+ copies `imx/epdc.fw`, `imx/epdc_tolino-epdc.fw`)
and `imx/tolino-splash.pgm`.

## Waveform

The panel waveform is the Netronix blob on the internal eMMC at byte
offset `0x700000` (16-byte NTX header at `0x6ffff0`, little-endian payload
size at header offset 8; 1 121 199 bytes on the tested device). The vendor
U-Boot passes it to Android as `waveform_p=… waveform_sz=1121280`. It has
the Freescale/E Ink header the driver expects: 6 modes, 14 temperature
ranges 0–48 °C (TRT at offset 48). Extract it from your own device; it is
not redistributed here.

## DT properties used by the driver

- `fsl,panel-*`, `fsl,vscan-holdoff`, `fsl,sdoe*`, `fsl,gd*-offs`,
  `fsl,num-ce`: panel mode. Values equal the vendor kernel's `E60XC5`
  mode entry, which the vendor selects for hwconfig `DisplayResolution=1`.
- `fsl,panel-name = "ED060XG1"`: waveform file `imx/epdc_ED060XG1.fw`
  (fallback `imx/epdc.fw`).
- `fsl,rotate = <3>`: default FB_ROTATE_CCW → 758x1024 portrait.
- `tolino,epd-pmic = <&epd_pmic>`: TPS65185 for temperature readings.
- `fsl,probe-only` (optional): bounded bring-up mode, no fb registration.

## Behaviour

- Probe: waveform load → TPS65185 temperature → Mode0 INIT → fb
  registration → GC16 white → splash logo (waveform 3) (PGM, centered) → fbcon.
- Rotation: the no-PxP copy path rotates in software (UR/CW/UD/CCW) into
  the same layout the PxP would produce.
- Temperature: re-read on panel power-up, at most every 30 s.
- fbcon: draw calls are collected into a dirty rectangle and pushed as a
  partial DU update after 40 ms; palette mapped to pure black/white
  (DU does not drive mid-gray targets). Font: `fbcon=font:TER16x32`.
- Manual full update: `echo gc16 > /sys/class/graphics/fb0/update`
  (also `du`/`direct`, `gc4`, `init`, or a raw mode index `wf <n>`).
- Touch: the zForce firmware packs state (bits 0-1) and touch id
  (bits 2-7) into one byte (`neonode,packed-touch-state`), and scales its
  own portrait axes to the size the driver sends: `touchscreen-size-x/y =
  758/1024`, no swap (4-corner calibration within ~15 px).
- Console hidden on the panel: `fbcon=...,map:1` binds fbcon to a
  non-existent fb1, so the splash stays until the userspace UI
  (tolino-ui) draws. Re-attach: `echo 1 > /sys/class/vtconsole/vtcon1/bind`.
- Cursor blink off from boot: `fbcon=noblink` (new fbcon option).

## Findings (root causes during bring-up)

1. The 2.6 MB `wBF3…` blob found by pattern search in unpartitioned eMMC
   space is not the panel waveform (garbage temperature table, LUTs never
   completed). The real waveform is the NTX blob at `0x700000`.
2. `BUF_PIXEL_FORMAT_P4N` = 4-bit pixel in bits 7:4 of one byte per pixel
   (not packed); update buffers are 1 byte/pixel.
3. CCM EPDCPIX/EPDC_AXI dividers are literal (`parent / field`); the
   default CCF field+1 encoding ran the EPDC AXI master at 267 MHz.
4. `mxc_epdc_fb_wait_update_complete()` returns remaining jiffies; probe
   must not return that value.
5. `EPDC_SDCE0` and `EPDC_BDR1` must be muxed (vendor `mx50_rdp`
   `epdc_enable_pins`: 26 pads, pad ctl 0x6, SDSHR 0xf6); without SDCE0
   only part of the panel was driven.

Verified equal to the vendor kernel: all EPDC init register values
(`TCE_CTRL` 0x00040002 for hwconfig `DisplayBusWidth=0`, SDCFG, GDCFG,
POLARITY, FIFOCTRL, HSCAN/VSCAN, OE, TIMING1–3).

## VCOM

The TPS65185 powers up with VCOM = 0x0F8 (−2.48 V), which differs from the
chip's reset default (0x07D), i.e. it was programmed into the PMIC at the
factory. It matches the value printed on the panel's ribbon cable
(−2.48 V, verified). The hwconfig on this unit (v1.6) predates the vendor's
`VCOM_10mV_*` fields (v1.8) and the Android cmdline has no `vcom=`, so the
vendor uses the same retained value; the driver writes it back on enable.

The VCOM output itself is switched by the VCOM_CTRL GPIO: the regulator
raises it after the DISPLAY rails are up and drops it before they go down.
Without it the common electrode is undriven: blacks render gray and every
update fades the pixels outside its region (fixed in C45).

## Waveform modes

The waveform header has no mode names (mode_version 0x04, 6 modes). The
indices were checked on the panel with a 16-step gray ramp
(`echo "wf <n>" > /sys/class/graphics/fb0/update`, 2026-12-07):

| Index | Driver use | Observed |
|---|---|---|
| 0 | init (`init`) | full clear |
| 1 | DU (`du`/`direct`, fbcon) | black/white, fast |
| 2 | GC16 (`gc16`) | 16 gray levels |
| 3 | `gc4` (Freescale default) | 16 gray levels, deepest black; used for the splash logo and the UI's clean refreshes |
| 4 | – | no flash; A2-type fast black/white |
| 5 | – | 16 gray levels |

## Open items

- None for the display driver itself; DRM/KMS port is future work.
- Suspend: s2idle works (display, touch, Wi-Fi resume); no i.MX50 deep
  suspend yet.
