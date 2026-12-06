#!/bin/bash
# Claude: install Ubuntu 26.04 LTS (resolute, arm64) into the new pipa partition, from the running Ubuntu 25.04.
# Run as root from the ESP:  sudo bash /mnt/esp/build_2604.sh      (needs Wi-Fi; takes 30-90 minutes)
# Keeps the pipa kernel: copies this system's kernel modules + firmware + Qualcomm services into 26.04.
# Log: /mnt/esp/gpudump/build_2604_<time>.log  (22.RUN_ESP_GPUDUMP.bat fetches it to the PC)
set -euo pipefail
ESP=$(dirname "$(readlink -f "$0")")
mkdir -p "$ESP/gpudump"
LOG="$ESP/gpudump/build_2604_$(date +%Y%m%d_%H%M%S).log"
exec > >(tee -a "$LOG") 2>&1
step() { echo; echo "==== $* ===="; sync; }
die()  { echo "STOPPED: $*"; sync; exit 1; }

[ "$(id -u)" = 0 ] || die "run with sudo"
PU=$(tr -d ' \r\n' < "$ESP/EFI/pipaboot/u2604.partuuid") || die "no u2604.partuuid on the ESP (run 25 on the PC first)"
DEV=$(lsblk -rno PATH,PARTUUID | awk -v p="$PU" '$2==p{print $1; exit}')
[ -n "$DEV" ] || die "partition with PARTUUID $PU not found"
ROOTDEV=$(findmnt -no SOURCE /)
SIZE=$(lsblk -bdno SIZE "$DEV")
echo "target: $DEV  PARTUUID=$PU  size=$((SIZE/1024/1024/1024)) GB   (running system root: $ROOTDEV)"
[ "$DEV" != "$ROOTDEV" ] || die "target is the running root partition"
[ "$SIZE" -gt $((30*1024*1024*1024)) ] && [ "$SIZE" -lt $((50*1024*1024*1024)) ] || die "target size is not ~40 GB"
findmnt -rno SOURCE | grep -qx "$DEV" && die "target is mounted - unmount it first"
KVER=$(uname -r)
[ -d "/lib/modules/$KVER" ] || die "no /lib/modules/$KVER"
USERNAME=${SUDO_USER:-ubuntu}
MNT=/mnt/u2604
SUITE=resolute
MIRROR=http://ports.ubuntu.com/ubuntu-ports

if ! blkid -o value -s LABEL "$DEV" 2>/dev/null | grep -qx ubuntu2604; then
  echo; echo "This will FORMAT $DEV (the new, empty 40 GB partition) as ext4 'ubuntu2604'."
  read -r -p "Type YES to continue: " a; [ "$a" = YES ] || die "cancelled"
  step "1/7 format"
  mkfs.ext4 -F -L ubuntu2604 "$DEV"
else
  echo "already formatted as ubuntu2604 - continuing (re-run safe)"
fi
mkdir -p "$MNT"; mount "$DEV" "$MNT"
cleanup() { for m in dev/pts dev proc sys run; do umount -l "$MNT/$m" 2>/dev/null || true; done; umount -l "$MNT" 2>/dev/null || true; }
trap cleanup EXIT

step "2/7 debootstrap $SUITE (base system)"
if [ ! -x "$MNT/usr/bin/apt-get" ]; then
  apt-get install -y debootstrap
  [ -e /usr/share/debootstrap/scripts/$SUITE ] || ln -s gutsy /usr/share/debootstrap/scripts/$SUITE
  debootstrap --keyring=/usr/share/keyrings/ubuntu-archive-keyring.gpg --arch=arm64 --components=main,restricted,universe,multiverse $SUITE "$MNT" $MIRROR
else
  echo "base system already there - skipping"
fi

step "3/7 base configuration"
cat > "$MNT/etc/apt/sources.list.d/ubuntu.sources" <<EOF
Types: deb
URIs: $MIRROR
Suites: $SUITE $SUITE-updates $SUITE-backports $SUITE-security
Components: main restricted universe multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
rm -f "$MNT/etc/apt/sources.list"
echo "PARTUUID=$PU / ext4 errors=remount-ro 0 1" > "$MNT/etc/fstab"
cp /etc/hostname "$MNT/etc/hostname"
cp /etc/hosts "$MNT/etc/hosts"
cp -P /etc/localtime "$MNT/etc/localtime"; cp /etc/timezone "$MNT/etc/timezone" 2>/dev/null || true
cp /etc/default/locale "$MNT/etc/default/locale" 2>/dev/null || true
# never let package scripts look for a kernel/bootloader to install: pipa boots from the ESP menu
mkdir -p "$MNT/etc/apt/preferences.d"
cat > "$MNT/etc/apt/preferences.d/no-kernel-no-grub" <<EOF
Package: linux-image-* linux-generic* linux-headers-* grub-efi* grub-pc* shim-signed flash-kernel
Pin: version *
Pin-Priority: -1
EOF

step "4/7 pipa kernel modules + firmware (from this system)"
mkdir -p "$MNT/usr/lib/modules" "$MNT/usr/lib/firmware"
rsync -a "/lib/modules/$KVER" "$MNT/usr/lib/modules/" 2>/dev/null || cp -a "/lib/modules/$KVER" "$MNT/usr/lib/modules/"
cp -a /lib/firmware/. "$MNT/usr/lib/firmware/"
for d in /etc/modprobe.d /etc/modules-load.d; do cp -a "$d/." "$MNT$d/" 2>/dev/null || true; done
du -sh "$MNT/usr/lib/modules/$KVER" "$MNT/usr/lib/firmware"

step "5/7 chroot: desktop + Qualcomm services (the long part)"
for m in dev dev/pts proc sys run; do mkdir -p "$MNT/$m"; mount --bind "/$m" "$MNT/$m"; done
chroot "$MNT" /bin/bash -euo pipefail <<'CHROOT'
export DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8
apt-get update
apt-get -y full-upgrade
apt-get install -y locales sudo network-manager wpasupplicant rsync curl wget gpg ca-certificates
locale-gen en_US.UTF-8 en_IN.UTF-8 || true
# Firefox from Mozilla first, so the desktop does not pull the snap-based firefox
install -d -m 0755 /etc/apt/keyrings
wget -q https://packages.mozilla.org/apt/repo-signing-key.gpg -O /etc/apt/keyrings/packages.mozilla.org.asc
echo "deb [signed-by=/etc/apt/keyrings/packages.mozilla.org.asc] https://packages.mozilla.org/apt mozilla main" > /etc/apt/sources.list.d/mozilla.list
printf 'Package: *\nPin: origin packages.mozilla.org\nPin-Priority: 1000\n' > /etc/apt/preferences.d/mozilla
apt-get update
apt-get install -y --allow-downgrades firefox || echo "WARN: Firefox install failed (can be done later)"
apt-get install -y ubuntu-desktop-minimal
apt-get install -y qrtr-tools rmtfs tqftpserv pd-mapper || apt-get install -y rmtfs tqftpserv pd-mapper || echo "WARN: some Qualcomm services not available"
apt-get install -y bluez alsa-utils kmod pciutils usbutils wireless-regdb || true
CHROOT

step "6/7 user, Wi-Fi profiles, services"
if ! chroot "$MNT" id "$USERNAME" >/dev/null 2>&1; then
  chroot "$MNT" useradd -m -s /bin/bash -G sudo,adm,audio,video,plugdev,netdev,dialout "$USERNAME" 2>/dev/null \
   || chroot "$MNT" useradd -m -s /bin/bash -G sudo,adm,audio,video,plugdev "$USERNAME"
fi
HASH=$(awk -F: -v u="$USERNAME" '$1==u{print $2}' /etc/shadow)
[ -n "$HASH" ] && chroot "$MNT" usermod -p "$HASH" "$USERNAME"     # same password as on 25.04
mkdir -p "$MNT/etc/NetworkManager/system-connections"
cp -a /etc/NetworkManager/system-connections/. "$MNT/etc/NetworkManager/system-connections/" 2>/dev/null || true
chmod 600 "$MNT"/etc/NetworkManager/system-connections/* 2>/dev/null || true
for s in rmtfs tqftpserv pd-mapper NetworkManager gdm3 bluetooth; do chroot "$MNT" systemctl enable "$s" 2>/dev/null || true; done
chroot "$MNT" systemctl set-default graphical.target || true

step "7/7 check"
ls "$MNT/usr/lib/modules"; chroot "$MNT" bash -c 'grep PRETTY /etc/os-release; dpkg -l | grep -cE "^ii"; id '"$USERNAME"
df -h "$MNT"
sync
echo; echo "DONE. Reboot and pick 'Ubuntu 26.04' in the boot menu. Log: $LOG"
