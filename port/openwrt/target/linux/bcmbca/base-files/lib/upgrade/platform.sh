# SPDX-License-Identifier: GPL-2.0-only
#
# ASUS RT-AX55 (Broadcom "pure UBI" firmware slot).
#
# OpenWrt lives in firmware slot 2 (mtd "image2"), a UBI device the vendor
# boot ROM and bootloader read:
#   filestruct_full.bin  static   boot files (device trees, second-stage
#                                 bootloader, vmlinux.lz)
#   rootfs_ubifs         dynamic  squashfs root
#   METADATA, METADATACOPY        slot sequence number; the higher slot boots
# Slot 1 keeps the vendor firmware and is never written.  Its sequence
# number V is read (slot attached read-only) to place this slot around it:
# V+1 to boot OpenWrt, V-1 while an upgrade is being written.
#
# The upgrade file is a tar with sysupgrade-asus_rt-ax55/{CONTROL,kernel,
# root,seqtable}: "kernel" is a complete boot file volume, "seqtable" the
# slot state record for every sequence number (1000 x 97 bytes).
#
# Order: write the low record, write and verify boot files and root, write
# the high record.  If power fails in between, the boot ROM takes the
# vendor slot instead of a half-written one.  Settings live in "rootfs_data" on a
# second UBI device (mtd "misc2"); it is emptied and, unless -n was given,
# the saved configuration is put back into it.

PART_NAME=firmware
REQUIRE_IMAGE_METADATA=1
RAMFS_COPY_BIN='ubiupdatevol ubirsvol ubiblock ubiattach ubidetach md5sum head wc'

RTAX55_DIR=sysupgrade-asus_rt-ax55
RTAX55_SLOT=image2
RTAX55_VENDOR=image1
RTAX55_DATA=misc2
RTAX55_REC=97		# size of one slot state record
RTAX55_SEQ_AT=58	# offset of the three sequence digits in it

# sequence digits of a slot state volume, or nothing if it holds none
rtax55_seq_read() { # volume
	local s="$(dd if=/dev/$1 bs=1 skip=$RTAX55_SEQ_AT count=3 2>/dev/null)"
	case "$s" in [0-9][0-9][0-9]) echo "$s";; esac
}

rtax55_seq_add() { # NNN delta -> NNN (wraps at 1000)
	local n="${1#0}"; n="${n#0}"
	printf '%03d' $(( (${n:-0} + $2 + 1000) % 1000 ))
}

# the vendor slot's sequence number; the slot is attached read-only for the
# moment of reading and detached again
rtax55_vendor_seq() {
	local mtd ubi vol s attached=
	mtd="$(find_mtd_index "$RTAX55_VENDOR")"
	[ -n "$mtd" ] || return 1
	ubi="$(nand_find_ubi "$RTAX55_VENDOR")"
	if [ -z "$ubi" ]; then
		ubiattach -m "$mtd" ${VID_OFFSET:+-O $VID_OFFSET} >/dev/null 2>&1 || return 1
		attached=1
		ubi="$(nand_find_ubi "$RTAX55_VENDOR")"
	fi
	[ -n "$ubi" ] && vol="$(nand_find_volume $ubi METADATA)"
	[ -n "$vol" ] && s="$(rtax55_seq_read $vol)"
	[ -n "$attached" ] && ubidetach -m "$mtd" >/dev/null 2>&1
	[ -n "$s" ] && echo "$s"
}

# write the slot state record for one sequence number from a table file
# (1000 records) and read it back
rtax55_put_rec() { # tablefile NNN volume
	local n="${2#0}" want got
	n="${n#0}"
	dd if="$1" of=/tmp/rtax55.rec bs=$RTAX55_REC skip=${n:-0} count=1 2>/dev/null
	[ "$(wc -c < /tmp/rtax55.rec)" = $RTAX55_REC ] &&
	[ "$(dd if=/tmp/rtax55.rec bs=1 skip=$RTAX55_SEQ_AT count=3 2>/dev/null)" = "$2" ] ||
		{ echo "no slot state for sequence $2 in $1"; return 1; }
	ubiupdatevol /dev/$3 /tmp/rtax55.rec || return 1
	want="$(md5sum < /tmp/rtax55.rec | cut -c1-32)"
	got="$(dd if=/dev/$3 bs=126976 2>/dev/null | head -c $RTAX55_REC | md5sum | cut -c1-32)"
	rm -f /tmp/rtax55.rec
	[ "$want" = "$got" ] || { echo "verify failed on $3 (sequence $2)"; return 1; }
	echo "written and verified: sequence $2 -> $3"
}

# the same, taking the table from the upgrade file
rtax55_write_seq() { # tar NNN volume
	local rc
	tar xOf "$1" "$RTAX55_DIR/seqtable" > /tmp/rtax55.seqtable || return 1
	rtax55_put_rec /tmp/rtax55.seqtable "$2" "$3"; rc=$?
	rm -f /tmp/rtax55.seqtable
	return $rc
}

rtax55_len() { tar xOf "$1" "$RTAX55_DIR/$2" 2>/dev/null | wc -c; }
rtax55_md5() { tar xOf "$1" "$RTAX55_DIR/$2" | md5sum | cut -c1-32; }

platform_check_image() {
	local f
	[ "$(board_name)" = "asus,rt-ax55" ] || { v "not an RT-AX55"; return 1; }
	for f in CONTROL kernel root seqtable; do
		[ "$(rtax55_len "$1" $f)" -gt 0 ] || { v "upgrade file has no $f"; return 1; }
	done
	tar xOf "$1" "$RTAX55_DIR/CONTROL" | grep -qx 'BOARD=asus_rt-ax55' || { v "upgrade file is for another board"; return 1; }
	[ "$(tar xOf "$1" "$RTAX55_DIR/root" 2>/dev/null | head -c 4)" = hsqs ] || { v "root is not a squashfs"; return 1; }
	[ "$(rtax55_len "$1" seqtable)" = $(( RTAX55_REC * 1000 )) ] || { v "bad slot state table"; return 1; }
	[ -n "$(nand_find_ubi "$RTAX55_SLOT")" ] || { v "slot 2 is not attached"; return 1; }
	return 0
}

# write one tar member into a volume and read it back
rtax55_write() { # tar member volume
	local len="$(rtax55_len "$1" $2)" want got
	tar xOf "$1" "$RTAX55_DIR/$2" | ubiupdatevol /dev/$3 -s $len - || return 1
	want="$(rtax55_md5 "$1" $2)"
	got="$(dd if=/dev/$3 bs=126976 2>/dev/null | head -c $len | md5sum | cut -c1-32)"
	[ "$want" = "$got" ] || { echo "verify failed on $3 ($2)"; return 1; }
	echo "written and verified: $2 -> $3 ($len bytes)"
}

rtax55_lebs() { # ubidev bytes
	local leb="$(cat /sys/class/ubi/$1/eraseblock_size)"
	echo $(( ($2 + leb - 1) / leb ))
}

rtax55_resize() { # ubidev volume lebs
	[ "$(cat /sys/class/ubi/$2/reserved_ebs)" = "$3" ] && return 0
	ubirsvol /dev/$1 -n ${2##*_} -S $3
}

rtax55_flash() {
	local tar_file="$1" ubi boot root md mc
	local need_boot need_root have_boot have_root avail
	local vseq hi lo

	ubi="$(nand_find_ubi "$RTAX55_SLOT")"
	[ -n "$ubi" ] || { echo "slot 2 is not attached"; return 1; }
	[ "$(cat /sys/class/ubi/$ubi/ro_mode)" = 0 ] || { echo "slot 2 is read-only"; return 1; }
	boot="$(nand_find_volume $ubi filestruct_full.bin)"
	root="$(nand_find_volume $ubi rootfs_ubifs)"
	md="$(nand_find_volume $ubi METADATA)"
	mc="$(nand_find_volume $ubi METADATACOPY)"
	[ -n "$boot" ] && [ -n "$root" ] && [ -n "$md" ] && [ -n "$mc" ] || { echo "slot 2 volumes not found"; return 1; }

	# The root volume gets what the new root needs plus a little; the boot
	# file volume grows when it has to and never shrinks.
	need_boot="$(rtax55_lebs $ubi "$(rtax55_len "$tar_file" kernel)")"
	need_root=$(( $(rtax55_lebs $ubi "$(rtax55_len "$tar_file" root)") + 2 ))
	have_boot="$(cat /sys/class/ubi/$boot/reserved_ebs)"
	have_root="$(cat /sys/class/ubi/$root/reserved_ebs)"
	avail="$(cat /sys/class/ubi/$ubi/avail_eraseblocks)"
	[ "$need_boot" -lt "$have_boot" ] && need_boot=$have_boot
	[ $(( need_boot + need_root )) -le $(( have_boot + have_root + avail )) ] || {
		echo "not enough room in slot 2: need $(( need_boot + need_root )) blocks, have $(( have_boot + have_root + avail ))"
		return 1
	}

	vseq="$(rtax55_vendor_seq)"
	if [ -n "$vseq" ]; then
		hi="$(rtax55_seq_add $vseq 1)"; lo="$(rtax55_seq_add $vseq -1)"
		echo "vendor slot is at sequence $vseq: this slot goes to $lo while writing, then $hi"
	else
		# no readable vendor slot: stay where this slot is now
		hi="$(rtax55_seq_read $md)"
		[ -n "$hi" ] || { echo "neither slot's sequence number can be read"; return 1; }
		lo="$(rtax55_seq_add $hi -2)"
		echo "vendor slot not readable: keeping this slot's sequence $hi"
	fi

	# nothing has been written yet: a failure up to here leaves the slot bootable
	nand_remove_ubiblock $root || return 1

	# from here until the last step the vendor slot is the one that boots
	rtax55_write_seq "$tar_file" $lo $mc || return 2
	rtax55_write_seq "$tar_file" $lo $md || return 2
	if [ "$need_root" -le "$have_root" ]; then
		rtax55_resize $ubi $root $need_root || return 2
		rtax55_resize $ubi $boot $need_boot || return 2
	else
		rtax55_resize $ubi $boot $need_boot || return 2
		rtax55_resize $ubi $root $need_root || return 2
	fi
	rtax55_write "$tar_file" kernel $boot || return 2
	rtax55_write "$tar_file" root $root || return 2
	rtax55_write_seq "$tar_file" $hi $mc || return 2
	rtax55_write_seq "$tar_file" $hi $md || return 2
	sync
	return 0
}

rtax55_settings() {
	local ubi vol
	ubi="$(nand_find_ubi "$RTAX55_DATA")"
	[ -n "$ubi" ] && vol="$(nand_find_volume $ubi rootfs_data)"
	[ -n "$vol" ] || { echo "no settings volume: nothing to carry over"; return 0; }
	# an empty volume gets a new filesystem on its next mount
	ubiupdatevol /dev/$vol -t || { echo "could not empty the settings volume; old overlay kept"; return 0; }
	[ -f "$UPGRADE_BACKUP" ] || return 0
	mkdir -p /tmp/new_root
	mount -t ubifs /dev/$vol /tmp/new_root || { echo "could not mount the settings volume; configuration not restored"; return 0; }
	cp "$UPGRADE_BACKUP" "/tmp/new_root/$BACKUP_FILE" && echo "configuration saved for the next boot"
	umount /tmp/new_root
}

platform_do_upgrade() {
	local rc
	rtax55_flash "$1"; rc=$?
	case $rc in
	0)
		rtax55_settings
		echo "upgrade completed"
		;;
	1)
		echo "upgrade not started; the installed system is unchanged"
		;;
	*)
		echo "UPGRADE FAILED after writing began."
		echo "Slot 2 is marked below the vendor firmware: the next boot is the vendor firmware in slot 1."
		;;
	esac
	sync
	# reboot is done by the caller
	return 0
}
