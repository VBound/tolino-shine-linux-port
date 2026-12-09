#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build the Tolino Shine kernel from a clean Linux v6.12.119 plus this
# repository's patch, for install-sdcard.sh.
#
# usage: build-kernel.sh <vendor-dir> <outdir> [splash-image]
#
#   vendor-dir    output of backup-vendor.sh (the E Ink waveform is taken
#                 from its sd-head.bin and built into the kernel)
#   outdir        receives uImage-wifi-module, modules.tar and the build tree
#   splash-image  optional boot logo (any format PIL reads, needs
#                 python3-pil); without one the boot splash stays white
#
# Needs: arm-linux-gnueabihf-gcc, make, bc, bison, flex, libssl-dev,
# u-boot-tools (mkimage), python3, curl or wget, xz.
set -eu

VERSION=6.12.119
URL="https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$VERSION.tar.xz"
REPO=$(cd "$(dirname "$0")/.." && pwd)
PATCH="$REPO/iterations/tolino-epd-working-20261207/branch.diff"
CONFIG="$REPO/configs/tolino-shine-6.12.config"
MAKE="make ARCH=arm CROSS_COMPILE=${CROSS_COMPILE:-arm-linux-gnueabihf-} -j$(nproc)"

[ $# -ge 2 ] || { sed -n '3,17p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
vendor=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
splash=${3:-}
src="$out/linux-$VERSION"
fw="$out/firmware"

# 1. source: kernel.org tarball + patch
if [ ! -d "$src" ]; then
	tarball="$out/linux-$VERSION.tar.xz"
	[ -f "$tarball" ] || {
		curl -fL -o "$tarball.part" "$URL" 2>/dev/null ||
			wget -O "$tarball.part" "$URL"
		mv "$tarball.part" "$tarball"
	}
	tar -xf "$tarball" -C "$out"
	patch -d "$src" -p1 -s < "$PATCH"
fi

# 2. built-in firmware: waveform from this unit, splash
mkdir -p "$fw/imx"
python3 -I "$REPO/scripts/extract-ntx-waveform.py" "$vendor/sd-head.bin" \
	"$fw/imx/epdc_ED060XG1.fw"
cp "$fw/imx/epdc_ED060XG1.fw" "$fw/imx/epdc.fw"
cp "$fw/imx/epdc_ED060XG1.fw" "$fw/imx/epdc_tolino-epdc.fw"
if [ -n "$splash" ]; then
	python3 -I "$REPO/scripts/make-splash-pgm.py" "$splash" "$fw/imx/tolino-splash.pgm"
else	# 16x16 white: the driver centres it, nothing is visible
	{ printf 'P5\n16 16\n255\n'; head -c 256 /dev/zero | tr '\0' '\377'; } \
		> "$fw/imx/tolino-splash.pgm"
fi

# 3. configure and build
cp "$CONFIG" "$src/.config"
"$src/scripts/config" --file "$src/.config" --set-str EXTRA_FIRMWARE_DIR "$fw"
$MAKE -C "$src" olddefconfig
$MAKE -C "$src" zImage modules nxp/imx/imx50-tolino-shine.dtb

# 4. uImage with appended DTB (the vendor U-Boot cannot pass a DTB)
cat "$src/arch/arm/boot/zImage" \
	"$src/arch/arm/boot/dts/nxp/imx/imx50-tolino-shine.dtb" > "$out/zImage-dtb"
mkimage -A arm -O linux -T kernel -C none -a 0x70008000 -e 0x70008000 \
	-n "Tolino 6.12" -d "$out/zImage-dtb" "$out/uImage-wifi-module" >/dev/null

# 5. modules
rm -rf "$out/modroot"
$MAKE -C "$src" INSTALL_MOD_PATH="$out/modroot" INSTALL_MOD_STRIP=1 modules_install >/dev/null
rm -f "$out/modroot/lib/modules/"*/build
tar -C "$out/modroot" -cf "$out/modules.tar" lib

echo "kernel $(cat "$src/include/config/kernel.release"): $out/uImage-wifi-module, $out/modules.tar"
