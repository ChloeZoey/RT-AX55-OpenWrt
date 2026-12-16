#!/bin/bash
# Emulator rehearsal of the flash install against the backup of firmware slot 2.
#
#   tools/test/slot-install-qemu.sh [KERNEL_DIR]
#
# KERNEL_DIR is a copy of the OpenWrt kernel build tree rebuilt with
# CONFIG_MTD_RAW_NAND and CONFIG_MTD_NAND_NANDSIM (default ~/rt-ax55-qemu-kernel).
# The guest writes the slot backup into a simulated NAND with the same bad
# block, then runs port/initramfs/slot-install twice:
#   stage A  root filesystem only (boot files and metadata must not change)
#   stage B  boot files and root, then metadata
# and after each stage prints the volume table and checksums, and mounts the
# new root through ubiblock.  Nothing here touches the router.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
Q=${1:-$HOME/rt-ax55-qemu-kernel}
W=${WORK:-$HOME/rt-ax55-wlshim-build/slotq}
SLOT=${SLOT:-$ROOT/stock/nand-backup-2026-12-11/mtd2.bin}
I=$ROOT/out/install
rm -rf "$W"; mkdir -p "$W/root/t"
# without a flash backup (or with SYNTH=1) the slot is synthesized in the emulator
if [ -z "$SYNTH" ] && [ -f "$SLOT" ]; then cp "$SLOT" "$W/root/t/slot.bin"; else echo "(no flash backup used: synthetic slot)"; fi
cp "$ROOT/tools/test/synth-slot.sh" "$I/seqtable.bin" "$W/root/t/"
cp "$I/filestruct.bin" "$I/METADATA.bin" "$I/root.squashfs" "$ROOT/port/initramfs/slot-install" "$W/root/t/"
cat > "$W/root/t/run.sh" <<'EOG'
#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc; mount -t sysfs sysfs /sys; mount -t tmpfs tmpfs /dev; mount -t tmpfs tmpfs /tmp
mkdevs() {
	for k in char block; do for l in /sys/dev/$k/*; do
		n=$(basename $(readlink $l)); mm=${l##*/}
		[ -e /dev/$n ] || mknod /dev/$n $(echo $k | cut -c1) ${mm%%:*} ${mm##*:}
	done; done
}
state() {
	for v in /sys/class/ubi/ubi0_*; do
		echo "  $(cat $v/name) id=${v##*_} type=$(cat $v/type) lebs=$(cat $v/reserved_ebs) bytes=$(cat $v/data_bytes) md5=$(dd if=/dev/${v##*/} bs=126976 2>/dev/null | head -c $(cat $v/data_bytes) | md5sum | cut -c1-32)"
	done
	echo "  avail=$(cat /sys/class/ubi/ubi0/avail_eraseblocks) bad=$(cat /sys/class/ubi/ubi0/bad_peb_count) reserved_bad=$(cat /sys/class/ubi/ubi0/reserved_for_bad)"
}
rootchk() {
	ubiblock -c /dev/ubi0_0; mkdevs; mkdir -p /mnt
	if mount -t squashfs -o ro /dev/ubiblock0_0 /mnt; then
		echo "  root mounted: $(ls /mnt | wc -l) entries; $(grep -h DISTRIB_DESCRIPTION /mnt/etc/openwrt_release 2>/dev/null)"
		umount /mnt
	else echo "  ROOT MOUNT FAILED"; fi
	ubiblock -r /dev/ubi0_0
}
mkdevs
M=$(grep "NAND simulator partition 0" /proc/mtd | sed 's/mtd\([0-9]*\):.*/\1/')
echo "simulated slot is mtd$M: $(grep "partition 0" /proc/mtd)"
if [ -f /t/slot.bin ]; then
	# the backup has its one bad block (399) in place: write around it
	dd if=/t/slot.bin of=/dev/mtd$M bs=131072 count=399 2>/dev/null
	dd if=/t/slot.bin of=/dev/mtd$M bs=131072 skip=400 seek=400 2>/dev/null
	rm /t/slot.bin
else
	. /t/synth-slot.sh; synth_slot $M 7
fi
ubiattach -m $M -O 2048; mkdevs
echo "== before"; state
echo "== stage A: root filesystem only"
VID_OFFSET=2048 sh /t/slot-install $M rootfs /t/root.squashfs; echo "STAGE_A_RC=$?"
echo "  file md5: root=$(md5sum < /t/root.squashfs | cut -c1-32)"
state; rootchk
echo "== detach and attach again"
ubidetach -m $M; ubiattach -m $M -O 2048; mkdevs; state
echo "== stage B: boot files and metadata"
VID_OFFSET=2048 sh /t/slot-install $M /t/filestruct.bin /t/METADATA.bin /t/root.squashfs; echo "STAGE_B_RC=$?"
echo "  file md5: filestruct=$(md5sum < /t/filestruct.bin | cut -c1-32) metadata=$(md5sum < /t/METADATA.bin | cut -c1-32)"
mkdevs; state; rootchk
ubidetach -m $M; ubiattach -m $M -O 2048; mkdevs
echo "== after a fresh attach"; state; rootchk
dmesg | grep -i -E "ubi.*(error|warn|corrupt)|squashfs.*error" | cut -c16-140 | head -10
echo TEST_DONE
poweroff -f
EOG
chmod +x "$W/root/t/run.sh"
(cd "$W/root" && find . | cpio -o -H newc 2>/dev/null > "$W/initrd.cpio")
qemu-system-arm -M virt,dumpdtb="$W/virt.dtb" -cpu cortex-a7 -m 1G >/dev/null 2>&1
# the dumped tree is padded to 1 MiB and does not boot as it is; recompile it
"$Q/scripts/dtc/dtc" -q -I dtb -O dts "$W/virt.dtb" > "$W/virt.dts"
"$Q/scripts/dtc/dtc" -q -I dts -O dtb "$W/virt.dts" > "$W/test.dtb"
timeout 100 qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 1G -nographic -no-reboot \
	-kernel "$Q/arch/arm/boot/zImage" -dtb "$W/test.dtb" -initrd "$W/initrd.cpio" \
	-append "console=ttyAMA0 loglevel=4 rdinit=/t/run.sh panic=-1 nandsim.id_bytes=0x20,0xa1,0x00,0x15 nandsim.parts=408 nandsim.badblocks=399" \
	< /dev/null 2>&1 | tr -d '\r' > "$W/log.txt" || true
sed -n '/simulated slot/,$p' "$W/log.txt"
grep -q "STAGE_A_RC=0" "$W/log.txt" && grep -q "STAGE_B_RC=0" "$W/log.txt" && grep -q TEST_DONE "$W/log.txt"
