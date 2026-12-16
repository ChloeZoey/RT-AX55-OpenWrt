#!/bin/sh
# mkdata.sh MTD : one-time setup of the settings store.  Formats the given
# partition (misc2) for UBI and creates one volume "rootfs_data" filling it.
# Refuses if the partition already holds a UBI device with that volume.
# The kernel creates the UBIFS filesystem on the first mount.
M=$1; [ -n "$M" ] || { echo "usage: mkdata.sh MTDNUM"; return 1 2>/dev/null || exit 1; }
[ "$(cat /sys/class/mtd/mtd$M/name)" = misc2 ] || grep -q "NAND simulator" /sys/class/mtd/mtd$M/name || { echo "mtd$M is not misc2"; return 1 2>/dev/null || exit 1; }
for d in /sys/class/ubi/ubi[0-9]*; do
	[ -f $d/mtd_num ] && [ "$(cat $d/mtd_num)" = "$M" ] && { echo "mtd$M is attached as ${d##*/}; nothing done"; return 1 2>/dev/null || exit 1; }
done
if ubiattach -m $M ${VID_OFFSET:+-O $VID_OFFSET} >/dev/null 2>&1; then
	for d in /sys/class/ubi/ubi[0-9]*; do [ -f $d/mtd_num ] && [ "$(cat $d/mtd_num)" = "$M" ] && U=${d##*/}; done
	if grep -qx rootfs_data /sys/class/ubi/${U}_*/name 2>/dev/null; then echo "rootfs_data already exists on $U; nothing done"; return 1 2>/dev/null || exit 1; fi
	ubidetach -m $M
fi
ubiformat /dev/mtd$M -y -q ${VID_OFFSET:+-s 2048 -O $VID_OFFSET} || { echo "ubiformat failed"; return 1 2>/dev/null || exit 1; }
ubiattach -m $M ${VID_OFFSET:+-O $VID_OFFSET} || { echo "attach failed"; return 1 2>/dev/null || exit 1; }
for d in /sys/class/ubi/ubi[0-9]*; do [ -f $d/mtd_num ] && [ "$(cat $d/mtd_num)" = "$M" ] && U=${d##*/}; done
$MKDEVS
ubimkvol /dev/$U -N rootfs_data -m || { echo "ubimkvol failed"; return 1 2>/dev/null || exit 1; }
$MKDEVS
echo "$U: rootfs_data lebs=$(cat /sys/class/ubi/${U}_0/reserved_ebs) bad=$(cat /sys/class/ubi/$U/bad_peb_count) reserved_bad=$(cat /sys/class/ubi/$U/reserved_for_bad)"
