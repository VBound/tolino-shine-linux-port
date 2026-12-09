#!/usr/bin/env bash
# Build the EPDC kernel and push it to the running Tolino over ssh
# (no SD card removal). Same build/image steps as epdc-deploy.sh.
#   device: /boot (mmcblk0p2, FAT) holds uImage-wifi-module, / holds modules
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
TAG="${TAG:-c21}"
UIMAGE="${CURRENT}/images/uImage-epdc-${TAG}"
ARCH=arm
CROSS_COMPILE=arm-linux-gnueabihf-
TOLINO_HOST="${TOLINO_HOST:-root@tolino}"
STAMP="$(date +%Y%m%d-%H%M%S)"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10 "$TOLINO_HOST")

die() { echo "ERROR: $*" >&2; exit 1; }

"${SSH[@]}" 'mountpoint -q /boot && test -f /boot/uImage-wifi-module' \
    || die "device unreachable or /boot/uImage-wifi-module missing"

echo "== 1/5 sync DTS + build =="
cp -a "$DTS" "${DTS}.before-${TAG}-${STAMP}"
cp -f "$DTS_SRC" "$DTS"
make -C "$KERNEL_SRC" O="$KERNEL_BUILD" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" \
    -j"$(nproc)" zImage modules

echo "== 2/5 DTB + uImage =="
dtc -I dts -O dtb -o "$DTB" "$DTS"
[[ "$(fdtget "$DTB" / model)" == "Tolino Shine E606E0" ]] || die "unexpected DTB model"
cp -a "$KERNEL_BUILD/arch/arm/boot/zImage" "$ZIMAGE"
cat "$ZIMAGE" "$DTB" > "$APPENDED"
mkimage -A arm -O linux -T kernel -C none -a 0x70008000 -e 0x70008000 \
    -n "Tolino 6.12 EPDC ${TAG}" -d "$APPENDED" "$UIMAGE" >/dev/null
LOCAL_HASH="$(sha256sum "$UIMAGE" | awk '{print $1}')"
echo "uImage $UIMAGE $LOCAL_HASH"

echo "== 3/5 stage modules =="
make -C "$KERNEL_SRC" O="$KERNEL_BUILD" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" \
    INSTALL_MOD_PATH="$STAGE" modules_install >/dev/null
KREL="$(cat "$KERNEL_BUILD/include/config/kernel.release")"
rm -f "$STAGE/lib/modules/$KREL/build"
tar -C "$STAGE" -czf "$STAGE/modules.tgz" lib/modules

echo "== 4/5 push modules + firmware + uImage =="
"${SSH[@]}" "rm -rf /lib/modules/$KREL.new && mkdir -p /lib/modules/$KREL.new"
"${SSH[@]}" "tar -C /tmp -xzf - && mv /lib/modules/$KREL /lib/modules/$KREL.old-$STAMP 2>/dev/null; \
    mv /tmp/lib/modules/$KREL /lib/modules/$KREL && rm -rf /tmp/lib /lib/modules/$KREL.new && depmod $KREL; \
    ls -1dt /lib/modules/$KREL.old-* 2>/dev/null | tail -n +2 | xargs -r rm -rf" \
    < "$STAGE/modules.tgz"
"${SSH[@]}" 'mkdir -p /lib/firmware/imx && cat > /lib/firmware/imx/epdc_ED060XG1.fw' \
    < "$CURRENT/firmware/imx/epdc_ED060XG1.fw"
# keep only the 2 newest on-device backups (all images are archived in current/images)
"${SSH[@]}" 'rm -f /boot/uImage-wifi-module.new; ls -1t /boot/uImage-wifi-module.bak-* 2>/dev/null | tail -n +3 | xargs -r rm -f'
"${SSH[@]}" "cp -a /boot/uImage-wifi-module /boot/uImage-wifi-module.bak-${TAG}-${STAMP} && \
    cat > /boot/uImage-wifi-module.new && sync"  < "$UIMAGE"
CARD_HASH="$("${SSH[@]}" 'sha256sum /boot/uImage-wifi-module.new' | awk '{print $1}')"
[[ "$LOCAL_HASH" == "$CARD_HASH" ]] || die "hash mismatch on device ($CARD_HASH); old image untouched"
"${SSH[@]}" 'mv /boot/uImage-wifi-module.new /boot/uImage-wifi-module && sync'

echo "== 5/5 done =="
echo "Verified on-device hash: $CARD_HASH"
echo "Rollback on device: /boot/uImage-wifi-module.bak-${TAG}-${STAMP}"
echo "Old modules kept at /lib/modules/$KREL.old-$STAMP"
echo "Reboot with: ssh $TOLINO_HOST reboot"
