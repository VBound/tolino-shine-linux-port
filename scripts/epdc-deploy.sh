#!/usr/bin/env bash
# Deploy the C13 EPDC kernel (P4N pack fix + ED060XG1 panel-name + probe-only
# removal) to the Tolino Shine SD card, following the established workflow:
#   out-of-tree build in build-6.12 -> dtc -> zImage+dtb append -> mkimage
#   -> SD card: /dev/sda1 = ext4 root (modules + firmware),
#               /dev/sda2 = FAT boot (uImage-wifi-module, .bak rollback)
set -Eeuo pipefail

PROJECT="${HOME}/tolino-kernel"
KERNEL_SRC="${PROJECT}/linux-6.12"
KERNEL_BUILD="${PROJECT}/build-6.12"
CURRENT="${PROJECT}/current"

DTS_SRC="${KERNEL_SRC}/arch/arm/boot/dts/nxp/imx/imx50-tolino-shine.dts"
DTS="${CURRENT}/source/imx50-tolino-shine.dts"
DTB="${CURRENT}/build/imx50-tolino-shine.dtb"
ZIMAGE="${CURRENT}/build/zImage"
APPENDED="${CURRENT}/build/zImage-appended"
UIMAGE="${CURRENT}/images/uImage-epdc-c21"

FW_SRC="${CURRENT}/firmware/imx"

ARCH=arm
CROSS_COMPILE=arm-linux-gnueabihf-
TOLINO_HOST="${TOLINO_HOST:-root@tolino}"
BOOT_MOUNT="/mnt/tolino-boot"
ROOT_MOUNT="/mnt/tolino-root"
STAMP="$(date +%Y%m%d-%H%M%S)"

die() { echo "ERROR: $*" >&2; exit 1; }
pause() { read -r -p "$*"; }
cleanup_mounts() {
    mountpoint -q "$BOOT_MOUNT" && sudo umount "$BOOT_MOUNT" || true
    mountpoint -q "$ROOT_MOUNT" && sudo umount "$ROOT_MOUNT" || true
}
trap cleanup_mounts EXIT

[[ -s "$DTS_SRC" ]] || die "missing $DTS_SRC"
[[ -f "$KERNEL_BUILD/.config" ]] || die "missing $KERNEL_BUILD/.config"
grep -q "CONFIG_FB_MXC_EPDC_TOLINO=y" "$KERNEL_BUILD/.config" \
    || die "build-6.12/.config lacks CONFIG_FB_MXC_EPDC_TOLINO=y"

echo "== 1/6 sync DTS (in-tree C13 -> current/source, with backup) =="
cp -a "$DTS" "${DTS}.before-c13-${STAMP}"
cp -f "$DTS_SRC" "$DTS"
grep -q 'fsl,panel-name = "ED060XG1"' "$DTS" || die "panel-name missing after sync"
grep -q 'fsl,probe-only' "$DTS" && die "probe-only still present after sync"

echo "== 2/6 build zImage + modules (incremental, O=build-6.12) =="
# O= builds refuse a source tree with in-tree artifacts; mrproper only removes
# untracked build output (the canonical config lives in build-6.12/.config)
if [[ -f "$KERNEL_SRC/.config" || -d "$KERNEL_SRC/include/generated" ]]; then
    echo "source tree has in-tree build artifacts -> make mrproper first"
    make -C "$KERNEL_SRC" ARCH="$ARCH" mrproper
fi
make -C "$KERNEL_SRC" O="$KERNEL_BUILD" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" -j"$(nproc)" zImage modules

echo "== 3/6 compile DTB =="
dtc -I dts -O dtb -o "$DTB" "$DTS"
MODEL="$(fdtget "$DTB" / model)"
[[ "$MODEL" == "Tolino Shine E606E0" ]] || die "unexpected DTB model: $MODEL"
PANEL_NAME="$(fdtget "$DTB" /epdc@41010000 fsl,panel-name 2>/dev/null || true)"
[[ "$PANEL_NAME" == "ED060XG1" ]] || die "fsl,panel-name not ED060XG1 in DTB (got: '$PANEL_NAME')"
echo "DTB epdc fsl,panel-name = $PANEL_NAME"

echo "== 4/6 append DTB + mkimage =="
cp -a "$KERNEL_BUILD/arch/arm/boot/zImage" "$ZIMAGE"
cat "$ZIMAGE" "$DTB" > "$APPENDED"
mkimage -A arm -O linux -T kernel -C none \
    -a 0x70008000 -e 0x70008000 \
    -n "Tolino 6.12 EPDC C21 rotate" \
    -d "$APPENDED" "$UIMAGE"
mkimage -l "$UIMAGE"
sha256sum "$UIMAGE"

echo
echo "== 5/6 shut down the Tolino, then move its SD card to this PC =="
echo "  ssh $TOLINO_HOST 'sync; systemctl poweroff'"
pause "Tolino powered off and SD card inserted? Press Enter (Ctrl+C to abort)..."

echo "Waiting for /dev/sda1 and /dev/sda2..."
for _ in $(seq 1 30); do
    [[ -b /dev/sda1 && -b /dev/sda2 ]] && break
    sleep 1
done
[[ -b /dev/sda1 ]] || die "/dev/sda1 not found"
[[ -b /dev/sda2 ]] || die "/dev/sda2 not found"
lsblk -o NAME,PATH,SIZE,FSTYPE,LABEL,MOUNTPOINTS /dev/sda
pause "Verify /dev/sda is the Tolino SD card. Enter to continue..."
cleanup_mounts
sudo mkdir -p "$ROOT_MOUNT" "$BOOT_MOUNT"

echo "== 6/6 install to SD: root (modules+firmware), boot (uImage) =="
sudo mount /dev/sda1 "$ROOT_MOUNT"
# build-6.12/.config has CONFIG_LOCALVERSION="-dirty" (LOCALVERSION_AUTO off),
# so every build reports the same "6.12.119-dirty+" module dir; replace it cleanly
# (the old dir has a dangling 'build' symlink which breaks modules_install)
KREL="$(cat "$KERNEL_BUILD/include/config/kernel.release")"
sudo rm -rf "$ROOT_MOUNT/lib/modules/$KREL"
sudo make -C "$KERNEL_SRC" O="$KERNEL_BUILD" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" \
    INSTALL_MOD_PATH="$ROOT_MOUNT" modules_install
sudo mkdir -p "$ROOT_MOUNT/lib/firmware/imx"
# C13 requests imx/epdc_ED060XG1.fw first, falls back to imx/epdc.fw
sudo cp -f -v "$FW_SRC/epdc_ED060XG1.fw" "$ROOT_MOUNT/lib/firmware/imx/epdc_ED060XG1.fw"
sudo cp -f -v "$FW_SRC/epdc.fw" "$ROOT_MOUNT/lib/firmware/imx/epdc.fw"
sync
sudo umount "$ROOT_MOUNT"

sudo mount /dev/sda2 "$BOOT_MOUNT"
# The 128M FAT boot partition fills up with old uImage copies; all of them are
# archived in current/images/ on the PC, so drop stale on-card copies when the
# partition is nearly full (keep the current boot image + config + dtb).
IMG_SIZE=$(stat -c %s "$UIMAGE")
FREE_KB=$(df -k --output=avail "$BOOT_MOUNT" | tail -1)
if [[ $((FREE_KB * 1024)) -lt $((IMG_SIZE * 3)) ]]; then
    echo "boot partition nearly full (${FREE_KB}K avail) - removing stale on-card uImage copies"
    sudo rm -f "$BOOT_MOUNT"/uImage-*.bak-* "$BOOT_MOUNT"/uImage-6.12.119-dirty \
        "$BOOT_MOUNT"/uImage-current "$BOOT_MOUNT"/uImage-good "$BOOT_MOUNT"/uImage.old \
        "$BOOT_MOUNT"/uImage-previous "$BOOT_MOUNT"/uImage-wifi "$BOOT_MOUNT"/uImage-wifi-module.new \
        "$BOOT_MOUNT"/uImage
fi
[[ -f "$BOOT_MOUNT/uImage-wifi-module" ]] && \
    sudo cp -a "$BOOT_MOUNT/uImage-wifi-module" "$BOOT_MOUNT/uImage-wifi-module.bak-c21-${STAMP}"
sudo cp -f -v "$UIMAGE" "$BOOT_MOUNT/uImage-wifi-module"
sync
LOCAL_HASH="$(sha256sum "$UIMAGE" | awk '{print $1}')"
CARD_HASH="$(sudo sha256sum "$BOOT_MOUNT/uImage-wifi-module" | awk '{print $1}')"
[[ "$LOCAL_HASH" == "$CARD_HASH" ]] || die "copied image hash mismatch"
sudo umount "$BOOT_MOUNT"
echo "Verified on-card image hash: $LOCAL_HASH"

echo
echo "DONE. Reinsert the SD card into the Tolino and power on."
echo "Then on the device (root):"
echo "  uname -a                 # version is always '6.12.119-dirty+' (CONFIG_LOCALVERSION);"
echo "                           # confirm C18 via build timestamp AFTER 2026-12-05 22:44 CET and build# > 47"
echo "  dmesg | grep -iE 'epdc|waveform'   # expect: waveform 'imx/epdc_ED060XG1.fw' loaded, no probe-only skip"
echo "  sh /root/epd-checks.sh   # visual checks V0-V4, log in /tmp/epd-checks.log"
echo "Rollback on the card: uImage-wifi-module.bak-c21-${STAMP}"
