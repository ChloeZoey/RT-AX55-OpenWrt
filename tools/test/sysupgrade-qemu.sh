#!/bin/bash
# Emulator rehearsal of lib/upgrade/platform.sh (the sysupgrade back end)
# on a simulated NAND holding the slot 2 and misc2 backups.
#
#   tools/test/sysupgrade-qemu.sh [KERNEL_DIR]
#
# Calls platform_check_image and platform_do_upgrade directly; the ramdisk
# switch that sysupgrade does first can only be tried on the router.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
Q=${1:-$HOME/rt-ax55-qemu-kernel}
W=${WORK:-$HOME/rt-ax55-wlshim-build/supq}
B=$ROOT/stock/nand-backup-2026-12-11
rm -rf "$W"; mkdir -p "$W/root/t" "$W/bad/sysupgrade-other"
# without a flash backup (or with SYNTH=1) the slots are synthesized in the emulator
if [ -z "$SYNTH" ] && [ -f "$B/mtd2.bin" ]; then
	cp "$B/mtd2.bin" "$W/root/t/slot.bin"; cp "$B/mtd4.bin" "$W/root/t/misc2.bin"; cp "$B/mtd1.bin" "$W/root/t/vendor.bin"
else echo "(no flash backup used: synthetic slots)"; fi
cp "$ROOT/tools/test/synth-slot.sh" "$W/root/t/"
cp "$ROOT/out/install/filestruct.bin" "$ROOT/out/install/root.squashfs" "$ROOT/out/install/seqtable.bin" "$W/root/t/"
cp "$ROOT/port/initramfs/slot-install" "$ROOT/port/initramfs/first-install" "$W/root/t/"
# rtax55-boot-stock with the emulator's partition names and file locations
sed -e 's|^include /lib/upgrade|include /lib/upgrade; . /t/platform.sh; . /t/simnames.sh|' \
    -e 's|^TAB=.*|TAB=/t/seqtable.bin|' "$ROOT/port/openwrt/target/linux/bcmbca/base-files/usr/sbin/rtax55-boot-stock" > "$W/root/t/boot-stock"
cat > "$W/root/t/simnames.sh" <<'EOS'
find_mtd_index() { case "$1" in slotsim) echo 0;; datasim) echo 1;; vendsim) echo 2;; esac; }
RTAX55_SLOT=slotsim; RTAX55_DATA=datasim; RTAX55_VENDOR=vendsim; export VID_OFFSET=2048
EOS
cp "$ROOT/out/install/rt-ax55-sysupgrade.bin" "$W/root/t/up.bin"
cp "$ROOT/tools/mkdata.sh" "$ROOT/port/openwrt/target/linux/bcmbca/base-files/lib/upgrade/platform.sh" "$W/root/t/"
echo BOARD=other > "$W/bad/sysupgrade-other/CONTROL"; (cd "$W/bad" && tar cf "$W/root/t/bad.bin" sysupgrade-other)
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
mkdevs; mkdir -p /tmp/sysinfo; echo asus,rt-ax55 > /tmp/sysinfo/board_name
grep "NAND simulator" /proc/mtd
if [ -f /t/slot.bin ]; then
	dd if=/t/slot.bin of=/dev/mtd0 bs=131072 count=399 2>/dev/null
	dd if=/t/slot.bin of=/dev/mtd0 bs=131072 skip=400 seek=400 2>/dev/null
	dd if=/t/misc2.bin of=/dev/mtd1 bs=131072 2>/dev/null
	# vendor slot copy (its factory bad block 160 is left empty)
	dd if=/t/vendor.bin of=/dev/mtd2 bs=131072 count=160 2>/dev/null
	dd if=/t/vendor.bin of=/dev/mtd2 bs=131072 skip=161 seek=161 2>/dev/null; rm /t/slot.bin /t/misc2.bin /t/vendor.bin
else
	. /t/synth-slot.sh; synth_slot 0 7; synth_slot 2 8
fi
ubiattach -m 0 -O 2048 >/dev/null; mkdevs
(MKDEVS=mkdevs; VID_OFFSET=2048; . /t/mkdata.sh 1) 2>&1 | tail -1; mkdevs
ubiblock -c /dev/ubi0_0; mkdevs
mkdir -p /o; mount -t ubifs ubi1:rootfs_data /o; mkdir -p /o/upper/etc; echo stale > /o/upper/etc/stale; umount /o
state() {
	for v in /sys/class/ubi/ubi0_*; do
		echo "  $(cat $v/name) lebs=$(cat $v/reserved_ebs) md5=$(dd if=/dev/${v##*/} bs=126976 2>/dev/null | head -c ${2:-$(cat $v/data_bytes)} | md5sum | cut -c1-32)"
	done
}
. /lib/functions.sh
include /lib/upgrade
. /t/platform.sh
# the simulator's partition names contain spaces; map two plain names
. /t/simnames.sh
seqs() { echo "  sequence now: slot=$(rtax55_seq_read $(nand_find_volume ubi0 METADATA))/$(rtax55_seq_read $(nand_find_volume ubi0 METADATACOPY)) vendor=$(rtax55_vendor_seq) (ubi devices attached: $(ls -d /sys/class/ubi/ubi[0-9] | wc -l))"; }
vend_md5() { dd if=/dev/mtd2 bs=131072 2>/dev/null | md5sum | cut -c1-32; }
VM=$(vend_md5); seqs
platform_check_image /t/bad.bin; echo "CHECK_BAD_RC=$? (must be 1)"
platform_check_image /t/up.bin; echo "CHECK_RC=$?"
for m in kernel root seqtable; do echo "  member $m: $(rtax55_len /t/up.bin $m) bytes md5=$(rtax55_md5 /t/up.bin $m)"; done
echo "== upgrade keeping settings"
echo dummy-config > /tmp/sysupgrade.tgz
UPGRADE_BACKUP=/tmp/sysupgrade.tgz; BACKUP_FILE=sysupgrade.tgz
platform_do_upgrade /t/up.bin; echo "UPGRADE_RC=$?"
ubidetach -m 0; ubiattach -m 0 -O 2048 >/dev/null; mkdevs
for v in /sys/class/ubi/ubi0_*; do n=$(cat $v/name); case $n in
	filestruct_full.bin) l=$(rtax55_len /t/up.bin kernel);; rootfs_ubifs) l=$(rtax55_len /t/up.bin root);; *) l=97;; esac
	echo "  $n lebs=$(cat $v/reserved_ebs) md5=$(dd if=/dev/${v##*/} bs=126976 2>/dev/null | head -c $l | md5sum | cut -c1-32)"; done
ubiblock -c /dev/ubi0_0; mkdevs; mkdir -p /mnt; mount -t squashfs -o ro /dev/ubiblock0_0 /mnt && echo "  root mounts: $(ls /mnt | wc -l) entries, platform.sh in it: $(ls /mnt/lib/upgrade/platform.sh 2>/dev/null | wc -l)"; umount /mnt
mount -t ubifs ubi1:rootfs_data /o && echo "  settings volume now holds: $(ls -A /o | tr '\n' ' ')"; umount /o
seqs
echo "== upgrade again, dropping settings, vendor slot moved to sequence 041"
ubiattach -m 2 -O 2048 >/dev/null; mkdevs
for n in METADATA METADATACOPY; do dd if=/t/seqtable.bin bs=97 skip=41 count=1 2>/dev/null > /tmp/r41; ubiupdatevol /dev/$(nand_find_volume ubi2 $n) /tmp/r41; done
ubidetach -m 2; VM=$(vend_md5)
UPGRADE_BACKUP=
platform_do_upgrade /t/up.bin; echo "UPGRADE2_RC=$?"
seqs; echo "  expected: slot=042/042 vendor=041"
echo "  vendor slot unchanged by the upgrade: $([ "$(vend_md5)" = "$VM" ] && echo yes || echo NO)"
echo "== rtax55-boot-stock (vendor at 041)"
sh /t/boot-stock --show | sed 's/^/  /'
sh /t/boot-stock | sed 's/^/  /'; seqs; echo "  expected: slot=040/040 vendor=041"
sh /t/boot-stock --openwrt | sed 's/^/  /'; seqs; echo "  expected: slot=042/042 vendor=041"
echo "  vendor slot unchanged by boot-stock: $([ "$(vend_md5)" = "$VM" ] && echo yes || echo NO)"
echo "== first-install on the same slot (vendor at 041)"
# no device manager here: attach both slots first so the nodes can be made
nand_remove_ubiblock $(nand_find_volume ubi0 rootfs_ubifs) 2>/dev/null
for n in METADATA METADATACOPY; do dd if=/t/seqtable.bin bs=97 skip=3 count=1 2>/dev/null > /tmp/r3; ubiupdatevol /dev/$(nand_find_volume ubi0 $n) /tmp/r3; done
ubiattach -m 2 -O 2048 >/dev/null; mkdevs; seqs
SLOT_MTD=0 VENDOR_MTD=2 sh /t/first-install /t/filestruct.bin /t/root.squashfs /t/seqtable.bin 2>&1 | grep -E "sequence|verified|done|OK|FAILED|missing|not" | sed 's/^/  /'
mkdevs; seqs; echo "  expected: slot=042/042 vendor=041"
ubidetach -m 2
echo "  vendor slot unchanged by first-install: $([ "$(vend_md5)" = "$VM" ] && echo yes || echo NO)"
ubiattach -m 1 -O 2048 >/dev/null 2>&1 || true; mkdevs
mount -t ubifs ubi1:rootfs_data /o && echo "  settings volume now holds: [$(ls -A /o | tr '\n' ' ')]"; umount /o
dmesg | grep -i -E "ubi.*(error|warn)|ubifs.*(error|warn)|squashfs.*error" | grep -v "layout volume\|failed to attach mtd1\|cannot reserve" | cut -c16-140 | head -8
echo TEST_DONE
EOG
chmod +x "$W/root/t/run.sh"
(cd "$W/root" && find . | cpio -o -H newc 2>/dev/null > "$W/initrd.cpio")
qemu-system-arm -M virt,dumpdtb="$W/virt.dtb" -cpu cortex-a7 -m 1G >/dev/null 2>&1
"$Q/scripts/dtc/dtc" -q -I dtb -O dts "$W/virt.dtb" > "$W/virt.dts"
"$Q/scripts/dtc/dtc" -q -I dts -O dtb "$W/virt.dts" > "$W/test.dtb"
timeout 150 qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 1G -nographic -no-reboot \
	-kernel "$Q/arch/arm/boot/zImage" -dtb "$W/test.dtb" -initrd "$W/initrd.cpio" \
	-append "console=ttyAMA0 loglevel=4 rdinit=/t/run.sh panic=-1 nandsim.id_bytes=0x20,0xa1,0x00,0x15 nandsim.parts=408,120 nandsim.badblocks=399" \
	< /dev/null 2>&1 | tr -d '\r' > "$W/log.txt" || true
sed -n '/NAND simulator partition 0/,/TEST_DONE/p' "$W/log.txt"
grep -q "CHECK_RC=0" "$W/log.txt" && grep -q "upgrade completed" "$W/log.txt" && grep -q TEST_DONE "$W/log.txt"
