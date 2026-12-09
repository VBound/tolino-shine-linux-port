#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Save the device-specific vendor data of a Tolino Shine that an install
# on a new SD card needs. None of it can be published (proprietary, and
# specific to each unit):
#
#   sd-head.bin   the first 15 MiB of the internal microSD, before the
#                 first partition: vendor U-Boot and its environment,
#                 hwconfig, E Ink waveform (at 0x700000), boot logos
#   wifi/         BCM43362 firmware and NVRAM of this board, if present
#                 (brcmfmac43362-sdio.tolino,shine-e606e0.{bin,txt})
#
# usage: backup-vendor.sh ssh <host> <outdir>      from a running Tolino
#        backup-vendor.sh card <device> <outdir>   from the original card in a
#                                                  card reader (needs root)
#
# Keep the result private and safe: without sd-head.bin the Tolino does
# not boot from a new card.
set -eu

HEAD_SECTORS=30720	# 15 MiB: everything before the first partition
WIFI="brcmfmac43362-sdio.tolino,shine-e606e0"

[ $# -eq 3 ] || { sed -n '3,20p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
mode=$1 src=$2 out=$3
mkdir -p "$out/wifi"
umask 077

case $mode in
ssh)
	ssh "root@$src" "dd if=/dev/mmcblk0 bs=512 count=$HEAD_SECTORS status=none" \
		> "$out/sd-head.bin"
	for ext in bin txt; do
		ssh "root@$src" "cat '/lib/firmware/brcm/$WIFI.$ext'" \
			> "$out/wifi/$WIFI.$ext" 2>/dev/null ||
			rm -f "$out/wifi/$WIFI.$ext"
	done
	;;
card)
	[ -b "$src" ] || { echo "$src: not a block device" >&2; exit 1; }
	dd if="$src" bs=512 count=$HEAD_SECTORS status=none > "$out/sd-head.bin"
	# the Wi-Fi files only exist on a card that already runs this port
	part=$(lsblk -lnpo NAME "$src" | sed -n 2p)
	m=$(mktemp -d)
	if [ -n "$part" ] && mount -o ro "$part" "$m" 2>/dev/null; then
		cp "$m/lib/firmware/brcm/$WIFI".* "$out/wifi/" 2>/dev/null || true
		umount "$m"
	fi
	rmdir "$m"
	;;
*)
	echo "unknown mode $mode (ssh or card)" >&2; exit 1 ;;
esac

size=$(wc -c < "$out/sd-head.bin")
magic=$(dd if="$out/sd-head.bin" bs=1 skip=$((0x6ffff0)) count=8 status=none | od -An -tx1 | tr -d ' \n')
if [ "$size" -ne $((HEAD_SECTORS * 512)) ] || [ "$magic" != fff5afff78563412 ]; then
	echo "sd-head.bin: wrong size ($size) or no waveform header - not a Tolino Shine card?" >&2
	exit 1
fi
[ -n "$(ls "$out/wifi")" ] ||
	echo "note: no board Wi-Fi files found; the install falls back to Debian's firmware"
(cd "$out" && find . -type f ! -name SHA256SUMS | sort | xargs sha256sum > SHA256SUMS)
echo "saved to $out:"
cat "$out/SHA256SUMS"
