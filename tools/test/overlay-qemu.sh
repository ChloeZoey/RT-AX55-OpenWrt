#!/bin/bash
# Emulator rehearsal of turning the misc2 partition (stock /jffs, JFFS2)
# into a UBI device with a "rootfs_data" volume for OpenWrt's settings.
#
#   tools/test/overlay-qemu.sh [KERNEL_DIR]
#
# Loads the misc2 backup into a simulated NAND, formats it for UBI, creates
# the volume, lets the kernel create UBIFS on first mount, writes a file and
# reads it back after a detach.  Nothing here touches the router.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
Q=${1:-$HOME/rt-ax55-qemu-kernel}
W=${WORK:-$HOME/rt-ax55-wlshim-build/ovlq}
rm -rf "$W"; mkdir -p "$W/root/t"
cp "$ROOT/stock/nand-backup-2026-12-11/mtd4.bin" "$W/root/t/misc2.bin"
cp "$ROOT/out/tftp/mkdata.sh" "$W/root/t/"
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
mkdevs
M=$(grep "NAND simulator partition 0" /proc/mtd | sed 's/mtd\([0-9]*\):.*/\1/')
grep "partition 0" /proc/mtd
dd if=/t/misc2.bin of=/dev/mtd$M bs=131072 2>/dev/null; rm /t/misc2.bin
MKDEVS=mkdevs VID_OFFSET=2048 . /t/mkdata.sh $M; echo "MKDATA_RC=$?"
mkdir -p /o; mount -t ubifs ubi0:rootfs_data /o && echo "first mount ok: $(df -k /o | tail -1 | awk '{print $2" KiB total, "$4" KiB free"}')"
dd if=/dev/urandom of=/o/blob bs=1024 count=3000 2>/dev/null; echo hello > /o/small; a=$(md5sum < /o/blob); sync
umount /o; ubidetach -m $M; ubiattach -m $M -O 2048 > /dev/null; mkdevs
mount -t ubifs ubi0:rootfs_data /o && b=$(md5sum < /o/blob)
[ "$a" = "$b" ] && [ "$(cat /o/small)" = hello ] && echo "READBACK_OK"
sh /t/mkdata.sh $M; echo "second run rc=$? (must refuse)"
dmesg | grep -i -E "ubi.*(error|warn)|ubifs.*(error|warn)" | cut -c16-140 | head -8
echo TEST_DONE
EOG
chmod +x "$W/root/t/run.sh"
(cd "$W/root" && find . | cpio -o -H newc 2>/dev/null > "$W/initrd.cpio")
qemu-system-arm -M virt,dumpdtb="$W/virt.dtb" -cpu cortex-a7 -m 1G >/dev/null 2>&1
"$Q/scripts/dtc/dtc" -q -I dtb -O dts "$W/virt.dtb" > "$W/virt.dts"
"$Q/scripts/dtc/dtc" -q -I dts -O dtb "$W/virt.dts" > "$W/test.dtb"
timeout 80 qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 1G -nographic -no-reboot \
	-kernel "$Q/arch/arm/boot/zImage" -dtb "$W/test.dtb" -initrd "$W/initrd.cpio" \
	-append "console=ttyAMA0 loglevel=4 rdinit=/t/run.sh panic=-1 nandsim.id_bytes=0x20,0xa1,0x00,0x15 nandsim.parts=120" \
	< /dev/null 2>&1 | tr -d '\r' > "$W/log.txt" || true
sed -n '/NAND simulator partition 0/,/TEST_DONE/p' "$W/log.txt"
grep -q "MKDATA_RC=0" "$W/log.txt" && grep -q READBACK_OK "$W/log.txt"
