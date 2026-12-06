#!/bin/sh
# Claude: delete the old Ubuntu 25.04 partition (Windows #36 = Linux sda37) and give its space to Ubuntu 26.04 (Windows #37 = Linux sda36), which sits
# directly before it. Run INSIDE Ubuntu 26.04 (its root stays mounted; ext4 grows online):
#   sudo sh /mnt/esp/merge_old_ubuntu.sh
# Everything on the old 25.04 partition is erased. A copy of the partition table is saved to the ESP first.
set -e
NEW_UUID=4fabadb8-27ac-4fa6-9436-d9000503ab9f
OLD_UUID=c277573b-773b-4223-b079-19c975bcc583
ESP=$(dirname "$(readlink -f "$0")")
die() { echo "STOPPED: $*"; exit 1; }
[ "$(id -u)" = 0 ] || die "run with sudo"
NEWDEV=$(readlink -f /dev/disk/by-partuuid/$NEW_UUID 2>/dev/null) || true
OLDDEV=$(readlink -f /dev/disk/by-partuuid/$OLD_UUID 2>/dev/null) || true
[ -b "$NEWDEV" ] || die "Ubuntu 26.04 partition not found"
[ -b "$OLDDEV" ] || die "old Ubuntu 25.04 partition not found (already removed?)"
ROOTDEV=$(readlink -f "$(findmnt -no SOURCE /)")
[ "$ROOTDEV" = "$NEWDEV" ] || die "this is not Ubuntu 26.04 (root is $ROOTDEV) - boot Ubuntu 26.04 from the menu"
findmnt -rno TARGET "$OLDDEV" >/dev/null 2>&1 && die "old partition is mounted - unmount it first"
DISK=/dev/$(lsblk -no PKNAME "$NEWDEV" | head -1)
[ "$DISK" = "/dev/$(lsblk -no PKNAME "$OLDDEV" | head -1)" ] || die "partitions are on different disks"
N=$(basename "$NEWDEV"); O=$(basename "$OLDDEV")
NNUM=$(cat /sys/class/block/$N/partition); ONUM=$(cat /sys/class/block/$O/partition)
NSTART=$(cat /sys/class/block/$N/start); NSIZE=$(cat /sys/class/block/$N/size); OSTART=$(cat /sys/class/block/$O/start)
echo "disk $DISK: Ubuntu 26.04 = partition $NNUM ($N), old 25.04 = partition $ONUM ($O)"
# (Linux numbers the GPT entries differently from Windows; the partitions are identified by PARTUUID)
[ "$ONUM" -gt "$NNUM" ] || die "unexpected partition order"
[ $((NSTART + NSIZE)) -eq "$OSTART" ] || die "old partition does not start right after the new one - not merging"
STAMP=$(date +%Y%m%d_%H%M%S)
sfdisk -d "$DISK" > "$ESP/gpt_backup_$STAMP.txt"; sync
echo "partition table saved to $ESP/gpt_backup_$STAMP.txt"
df -h / | tail -1
printf 'Erase the old Ubuntu 25.04 partition and add its space to Ubuntu 26.04? Type YES: '
read ans; [ "$ans" = YES ] || die "cancelled, nothing changed"
sfdisk --no-reread --delete "$DISK" "$ONUM"
echo ', +' | sfdisk --no-reread -N "$NNUM" "$DISK"
partx -d -n "$ONUM" "$DISK" 2>/dev/null || true
partx -u -n "$NNUM" "$DISK"
resize2fs "$NEWDEV"
sync
echo "==== done:"; lsblk -o NAME,SIZE,PARTUUID "$NEWDEV"; df -h / | tail -1
