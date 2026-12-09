#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Clean install of Debian 13 (trixie, armhf) with the Tolino Shine kernel,
# tolino-ui and tolino-carlink on an empty microSD card (or an image file).
#
# usage: sudo install-sdcard.sh [options] <target>
#
#   target            the card's block device (e.g. /dev/sdX, /dev/mmcblkN)
#                     or an image file to create (then see --size)
#   --vendor DIR      backup-vendor.sh output (required: U-Boot, hwconfig,
#                     waveform, board Wi-Fi files of your unit)
#   --kernel DIR      build-kernel.sh output (required: uImage-wifi-module,
#                     modules.tar)
#   --ssh-key FILE    public key for root over ssh (else a root password is
#                     asked for; it works on the UART console)
#   --wifi-ssid NAME  Wi-Fi network to join (with --wifi-psk)
#   --wifi-psk PASS   its passphrase
#   --lang CODE       language of the UI and system: de (default) or en
#   --timezone ZONE   default Europe/Berlin
#   --hostname NAME   default tolino
#   --logo FILE       home-screen logo, a PGM as tolino-ui expects (optional)
#   --mirror URL      Debian mirror, default http://deb.debian.org/debian
#   --size SIZE       image file size, default 4G
#   --yes             do not ask before erasing the target
#
# Needs (Debian/Ubuntu host): mmdebstrap, qemu-user-static (or
# qemu-user-binfmt), arm-linux-gnueabihf-gcc, make, fdisk (sfdisk),
# e2fsprogs, dosfstools, kmod, util-linux.
set -eu

REPO=$(cd "$(dirname "$0")/.." && pwd)
UI="$REPO/userspace/tolino-ui"
HEAD_SECTORS=30720		# vendor area before the first partition
BOOT_SECTORS=262144		# 128 MiB FAT32 boot partition at the end
DISK_ID=0xfb46c881		# the kernel command line boots root=PARTUUID=fb46c881-01
WIFI="brcmfmac43362-sdio.tolino,shine-e606e0"

vendor= kernel= sshkey= ssid= psk= lang=de tz=Europe/Berlin host=tolino
logo= mirror=http://deb.debian.org/debian size=4G yes= target=
usage() { sed -n '3,29p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
die() { echo "error: $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
	case $1 in
	--vendor) vendor=$2; shift ;;
	--kernel) kernel=$2; shift ;;
	--ssh-key) sshkey=$2; shift ;;
	--wifi-ssid) ssid=$2; shift ;;
	--wifi-psk) psk=$2; shift ;;
	--lang) lang=$2; shift ;;
	--timezone) tz=$2; shift ;;
	--hostname) host=$2; shift ;;
	--logo) logo=$2; shift ;;
	--mirror) mirror=$2; shift ;;
	--size) size=$2; shift ;;
	--yes) yes=1 ;;
	-h|--help) usage ;;
	-*) die "unknown option $1" ;;
	*) [ -z "$target" ] || usage; target=$1 ;;
	esac
	shift
done

# --- checks -----------------------------------------------------------------
[ -n "$target" ] && [ -n "$vendor" ] && [ -n "$kernel" ] || usage
[ "$(id -u)" -eq 0 ] || die "run as root (sudo)"
for t in mmdebstrap sfdisk mkfs.ext4 mkfs.vfat losetup depmod partprobe make \
	 arm-linux-gnueabihf-gcc; do
	command -v $t >/dev/null || die "$t not found"
done
[ -f "$vendor/sd-head.bin" ] || die "$vendor/sd-head.bin missing (run backup-vendor.sh)"
[ "$(wc -c < "$vendor/sd-head.bin")" -eq $((HEAD_SECTORS * 512)) ] ||
	die "$vendor/sd-head.bin has the wrong size"
[ "$(dd if="$vendor/sd-head.bin" bs=1 skip=$((0x6ffff0)) count=8 status=none |
     od -An -tx1 | tr -d ' \n')" = fff5afff78563412 ] ||
	die "$vendor/sd-head.bin: no waveform header, not a Tolino Shine card dump"
[ -f "$kernel/uImage-wifi-module" ] && [ -f "$kernel/modules.tar" ] ||
	die "$kernel: uImage-wifi-module / modules.tar missing (run build-kernel.sh)"
[ -z "$sshkey" ] || [ -f "$sshkey" ] || die "$sshkey not found"
[ -f "$UI/lang/$lang.lang" ] || [ "$lang" = en ] || die "no language file lang/$lang.lang"
[ -z "$ssid" ] || [ ${#psk} -ge 8 ] || die "--wifi-psk needs 8 to 63 characters"
case "$ssid$psk" in *\"*|*\\*) die "Wi-Fi name and passphrase must not contain \" or \\" ;; esac
[ -e "/usr/share/zoneinfo/$tz" ] || die "unknown time zone $tz"
[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] ||
	die "no binfmt handler for ARM: install qemu-user-static (or qemu-user-binfmt)"

# --- target -----------------------------------------------------------------
work=$(mktemp -d /tmp/tolino-install.XXXXXX)
loop=
cleanup() {
	set +e
	for m in "$work/root/boot" "$work/root"; do
		mountpoint -q "$m" && umount "$m"
	done
	[ -z "$loop" ] || losetup -d "$loop"
	rm -rf "$work"
}
trap cleanup EXIT INT TERM

if [ -b "$target" ]; then
	disk=$target
	[ "$(lsblk -dno TYPE "$disk")" = disk ] || die "$disk is a partition, give the whole card"
	if lsblk -lno MOUNTPOINT "$disk" | grep -q .; then
		die "$disk has mounted partitions: unmount them first"
	fi
	rootdev=$(findmnt -no SOURCE / | sed 's/\[.*//')
	case $rootdev in "$disk"*) die "$disk holds this PC's root filesystem" ;; esac
	bytes=$(blockdev --getsize64 "$disk")
	[ "$bytes" -le $((256 * 1024 * 1024 * 1024)) ] ||
		die "$disk is larger than 256 GiB: not an SD card?"
	lsblk -o NAME,SIZE,MODEL,TRAN "$disk"
else
	[ ! -e "$target" ] || die "$target exists: remove it or give a new file name"
	truncate -s "$size" "$target"
	loop=$(losetup --show -fP "$target")
	disk=$loop
	bytes=$(blockdev --getsize64 "$disk")
fi
[ "$bytes" -ge $((2 * 1024 * 1024 * 1024)) ] || die "$disk is smaller than 2 GiB"

if [ -z "$yes" ] && [ -b "$target" ]; then
	printf 'ALL DATA ON %s WILL BE ERASED. Type the device name to continue: ' "$disk"
	read -r answer
	[ "$answer" = "$disk" ] || die "aborted"
fi
if [ -z "$sshkey" ]; then
	echo "No --ssh-key given: choose a root password (console and ssh-less login)."
	while :; do
		stty -echo; printf 'root password: '; read -r rootpw; echo
		printf 'again: '; read -r rootpw2; stty echo; echo
		[ -n "$rootpw" ] && [ "$rootpw" = "$rootpw2" ] && break
		echo "passwords empty or different, again"
	done
fi

# --- 1. user space programs (before anything is erased) ---------------------
echo "== building tolino-ui and tolino-carlink"
cp -r "$UI" "$work/ui"
make -C "$work/ui" -s tolino-ui tolino-carlink

# --- 2. vendor area, partitions, file systems -------------------------------
echo "== writing the vendor area and partitions to $disk"
wipefs -aq "$disk"
dd if="$vendor/sd-head.bin" of="$disk" bs=512 count=$HEAD_SECTORS conv=fsync status=none
sectors=$((bytes / 512))
boot_start=$(( (sectors - BOOT_SECTORS) / 2048 * 2048 ))
sfdisk -q --no-reread --wipe never "$disk" <<EOF
label: dos
label-id: $DISK_ID
unit: sectors

start=$HEAD_SECTORS, size=$((boot_start - HEAD_SECTORS)), type=83
start=$boot_start, size=$BOOT_SECTORS, type=b
EOF
partprobe "$disk" 2>/dev/null || blockdev --rereadpt "$disk" || true
udevadm settle 2>/dev/null || sleep 2
p1=$(lsblk -lnpo NAME "$disk" | sed -n 2p)
p2=$(lsblk -lnpo NAME "$disk" | sed -n 3p)
[ -b "$p1" ] && [ -b "$p2" ] || die "partitions of $disk did not appear"
mkfs.ext4 -q -F -L tolino-root "$p1"
mkfs.vfat -F 32 -n BOOT "$p2" >/dev/null

mkdir -p "$work/root"
mount "$p1" "$work/root"
R=$work/root
rmdir "$R/lost+found"		# mmdebstrap wants an empty directory

# --- 3. Debian --------------------------------------------------------------
echo "== installing Debian trixie (armhf), this takes a while"
PKGS="systemd-sysv,udev,dbus,kmod,locales,tzdata,openssh-server,wpasupplicant,\
iw,iproute2,iputils-ping,systemd-resolved,systemd-timesyncd,firmware-brcm80211,\
dosfstools,e2fsprogs,ca-certificates,nano,less,evtest"
mmdebstrap --arch=armhf --variant=apt --include="$PKGS" \
	--components=main,non-free-firmware trixie "$R" \
	"deb $mirror trixie main non-free-firmware" \
	"deb $mirror trixie-updates main non-free-firmware" \
	"deb http://security.debian.org/debian-security trixie-security main non-free-firmware"
mklost+found "$R/lost+found" >/dev/null 2>&1 || mkdir -m 700 "$R/lost+found"

# --- 4. kernel, modules, firmware -------------------------------------------
echo "== kernel and firmware"
mkdir -p "$R/boot"
mount "$p2" "$R/boot"
cp "$kernel/uImage-wifi-module" "$R/boot/"
tar --keep-directory-symlink -xf "$kernel/modules.tar" -C "$R"	# /lib -> usr/lib
for v in "$R"/lib/modules/*; do depmod -b "$R" "$(basename "$v")"; done
if [ -f "$vendor/wifi/$WIFI.bin" ]; then
	cp "$vendor/wifi/$WIFI".* "$R/lib/firmware/brcm/"
else	# Debian's BCM43362 firmware + NVRAM of a similar Netronix board
	echo "warning: no board Wi-Fi files in $vendor/wifi, using Debian's (untested)"
	ln -sf "brcmfmac43362-sdio.kobo,tolino-shine2hd.txt" \
		"$R/lib/firmware/brcm/$WIFI.txt"
fi

# --- 5. system configuration ------------------------------------------------
echo "== configuring"
echo "$host" > "$R/etc/hostname"
printf '127.0.0.1\tlocalhost\n127.0.1.1\t%s\n::1\t\tlocalhost ip6-localhost ip6-loopback\n' \
	"$host" > "$R/etc/hosts"
cat > "$R/etc/fstab" <<EOF
UUID=$(blkid -s UUID -o value "$p1")  /      ext4  defaults,noatime  0 1
UUID=$(blkid -s UUID -o value "$p2")  /boot  vfat  defaults,noatime,nofail,umask=0077  0 2
tmpfs  /tmp  tmpfs  defaults,nosuid,nodev  0 0
EOF
ln -sf "../usr/share/zoneinfo/$tz" "$R/etc/localtime"
case $lang in
de) loc=de_DE.UTF-8 ;;
*)  loc=en_US.UTF-8 ;;
esac
sed -i -e "s/^# *\($loc UTF-8\)/\1/" -e 's/^# *\(en_US.UTF-8 UTF-8\)/\1/' "$R/etc/locale.gen"
chroot "$R" locale-gen >/dev/null
echo "LANG=$loc" > "$R/etc/default/locale"

# console: only errors on the UART, keep evbug quiet, load Wi-Fi at boot
echo 'kernel.printk = 3 4 1 3' > "$R/etc/sysctl.d/99-console-loglevel.conf"
echo 'blacklist evbug' > "$R/etc/modprobe.d/tolino-no-evbug.conf"
echo brcmfmac > "$R/etc/modules-load.d/brcmfmac.conf"
# tolino-ui owns the frontlight level
ln -sf /dev/null "$R/etc/systemd/system/systemd-backlight@backlight:tolino-frontlight.service"

# network: wpa_supplicant + systemd-networkd (DHCP) + systemd-resolved
mkdir -p "$R/etc/systemd/network" "$R/etc/wpa_supplicant"
printf '[Match]\nName=wlan0\n\n[Network]\nDHCP=yes\nIPv6AcceptRA=yes\n' \
	> "$R/etc/systemd/network/25-wlan0.network"
{
	printf 'ctrl_interface=/run/wpa_supplicant\nupdate_config=1\np2p_disabled=1\ncountry=DE\n'
	[ -z "$ssid" ] || printf 'network={\n\tssid="%s"\n\tpsk="%s"\n}\n' "$ssid" "$psk"
} > "$R/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"
chmod 600 "$R/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"
ln -sf ../run/systemd/resolve/stub-resolv.conf "$R/etc/resolv.conf"

# root login
if [ -n "$sshkey" ]; then
	install -d -m 700 "$R/root/.ssh"
	install -m 600 "$sshkey" "$R/root/.ssh/authorized_keys"
	chroot "$R" passwd -dq root	# no password: console login without one
else
	echo "root:$rootpw" | chroot "$R" chpasswd
fi

# tolino-ui, tolino-carlink
install -m 755 "$work/ui/tolino-ui" "$work/ui/tolino-carlink" "$R/usr/local/bin/"
install -d "$R/usr/local/share/tolino-ui/fonts" "$R/usr/local/share/tolino-ui/lang" \
	"$R/etc/tolino-ui" "$R/var/lib/tolino-ui"
install -m 644 "$UI"/fonts/*.ttf "$UI"/fonts/OFL.txt "$R/usr/local/share/tolino-ui/fonts/"
install -m 644 "$UI"/lang/*.lang "$R/usr/local/share/tolino-ui/lang/"
rm -f "$R/usr/local/share/tolino-ui/lang/template.lang"
echo "$lang" > "$R/etc/tolino-ui/language"
[ -z "$logo" ] || install -m 644 "$logo" "$R/usr/local/share/tolino-ui/home-logo.pgm"
install -m 644 "$UI/tolino-ui.service" "$UI/tolino-carlink.service" "$R/etc/systemd/system/"

systemctl --root="$R" enable systemd-networkd systemd-resolved systemd-timesyncd \
	wpa_supplicant@wlan0 ssh tolino-ui tolino-carlink >/dev/null 2>&1
# ssh host keys are created on the device at first boot, not shared between cards
rm -f "$R"/etc/ssh/ssh_host_*
cat > "$R/etc/systemd/system/ssh-hostkeys.service" <<'EOF'
[Unit]
Description=Create SSH host keys
Before=ssh.service
ConditionPathExists=!/etc/ssh/ssh_host_ed25519_key

[Service]
Type=oneshot
ExecStart=/usr/bin/ssh-keygen -A

[Install]
WantedBy=multi-user.target
EOF
systemctl --root="$R" enable ssh-hostkeys >/dev/null 2>&1
rm -f "$R/etc/machine-id" && touch "$R/etc/machine-id"	# new one at first boot

# --- 6. done ----------------------------------------------------------------
sync
umount "$R/boot" "$R"
echo "== done: $target"
echo "Insert the card into the Tolino and switch it on. First boot takes about a"
echo "minute; then: ssh root@$host (or the UART console, 115200 8N1)."
[ -n "$ssid" ] || echo "No Wi-Fi configured: add a network to /etc/wpa_supplicant/wpa_supplicant-wlan0.conf."
[ -b "$target" ] || echo "Image file: write it with dd; the root partition has the image size."
