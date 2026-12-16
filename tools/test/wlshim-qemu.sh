#!/bin/bash
# Emulator smoke test for the WLAN compatibility layer.
#
#   tools/test/wlshim-qemu.sh [OPENWRT_DIR] [extra kernel args]
#
# Boots the OpenWrt kernel on QEMU's generic ARM board, loads cfg80211,
# c41shim.ko and wlblob.ko, runs the 4.1-ABI self-test driver and prints
# the kernel log.  There is no radio in the emulator, so this exercises
# module loading, relocation, driver registration and the compatibility
# layer's network path only.  WITH_RADIO=1 adds the virtual PCI host node
# over plain zero-filled memory (the stock probe then crashes: no model).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
EXTRA=$2
W=${WORK:-$HOME/rt-ax55-wlshim-build/qemu}
KB=$(ls -d "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic | head -1)
KDIR=$(ls -d "$KB"/linux-6.* | head -1)
DTC=$KDIR/scripts/dtc/dtc
rm -rf "$W"; mkdir -p "$W/root"/{bin,proc,sys,dev,lib/firmware/c41}

# 2 GiB so that 0x80000000-0x87ffffff exists; the kernel is limited to
# 256 MiB with mem= and the rest stands in for device registers.
qemu-system-arm -M virt,dumpdtb="$W/virt.dtb" -cpu cortex-a7 -m 2G >/dev/null 2>&1
"$DTC" -q -I dtb -O dts "$W/virt.dtb" > "$W/virt.dts"
GIC=$(grep -A12 'intc@8000000' "$W/virt.dts" | grep -o 'phandle = <[^>]*>' | head -1 | grep -o '0x[0-9a-f]*')
# The radio node is only added on request: with all-zero registers the stock
# driver's probe gets far enough to crash inside its own code.
[ -n "$WITH_RADIO" ] && cat >> "$W/virt.dts" <<EOF
/ {
	pci@85000000 {
		compatible = "brcm,bcm47622-vpci";
		device_type = "pci";
		#address-cells = <3>;
		#size-cells = <2>;
		bus-range = <1 1>;
		ranges = <0x02000000 0 0x85000000 0 0x85000000 0 0x02000000>;
		reg = <0 0x85000000 0 0x01000000>,
		      <0 0x86000000 0 0x01000000>,
		      <0 0x80320100 0 0x20>;
		reg-names = "wlan0", "wlan1", "pmb";
		interrupt-parent = <$GIC>;
		interrupts = <0 47 4>, <0 51 4>, <0 48 4>, <0 52 4>;
		interrupt-names = "wlan0-d11mac", "wlan1-d11mac", "wlan0-m2m", "wlan1-m2m";
	};
};
EOF
"$DTC" -q -I dts -O dtb "$W/virt.dts" > "$W/test.dtb"

# shell for the test: a static BusyBox if one was put in dl/, otherwise
# the one OpenWrt just built, with its C library
if [ -z "$NO_STATIC_BUSYBOX" ] && [ -f "$ROOT/dl/busybox-armv7l" ]; then
	cp "$ROOT/dl/busybox-armv7l" "$W/root/bin/busybox"; chmod +x "$W/root/bin/busybox"
else
	RB=$(ls -d "$OWRT"/build_dir/target-arm_*/root-bcmbca | head -1)
	mkdir -p "$W/root/lib" "$W/root/sbin" "$W/root/usr/bin" "$W/root/usr/sbin"
	cp -a "$RB"/bin/. "$W/root/bin/"; cp -a "$RB"/sbin/. "$W/root/sbin/"
	# OpenWrt's insmod needs its own libraries too
	rsync -a --exclude=modules --exclude=firmware "$RB"/lib/ "$W/root/lib/"
	mkdir -p "$W/root/lib/modules/$(cat "$KDIR/include/config/kernel.release")"	# it insists on this folder
fi
cp "$ROOT/out/wlshim/"*.ko "$W/root/"
BP=$(ls -d "$KB"/mac80211-regular/backports-* | head -1)
cp "$BP/compat/compat.ko" "$BP/net/wireless/cfg80211.ko" "$W/root/"
[ -f "$ROOT/out/wlshim/otioctl" ] && cp "$ROOT/out/wlshim/otioctl" "$W/root/"
mkdir -p "$W/root/etc"; echo "root:x:0:0::/:/bin/sh" > "$W/root/etc/passwd"; echo "nobody:x:65534:65534::/:/bin/sh" >> "$W/root/etc/passwd"
[ -f "$ROOT/out/wlshim/nvram.txt" ] && cp "$ROOT/out/wlshim/nvram.txt" "$W/root/lib/firmware/c41/"
cat > "$W/root/init" <<'EOF'
#!/bin/busybox sh
export PATH=/bin:/sbin
/bin/busybox --install -s /bin 2>/dev/null
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
echo "=== insmod cfg80211"; insmod /compat.ko && insmod /cfg80211.ko; echo "rc=$?"
echo "=== insmod c41shim"; insmod /c41shim.ko; echo "rc=$?"
echo "=== insmod wlblob";  insmod /wlblob.ko;  echo "rc=$?"
sleep 2
if [ -f /c41test.ko ]; then
	echo "=== self-test driver (4.1 ABI echo device)"
	insmod /c41test.ko; echo "rc=$?"
	ifconfig ot0 10.9.9.1 netmask 255.255.255.0 up; echo "up rc=$?"
	ping -c 4 -W 1 10.9.9.2 >/dev/null 2>&1
	sleep 2
	ifconfig ot0 | grep -E 'HWaddr|packets'
	/otioctl ot0 1000
	su -s /bin/sh nobody -c '/otioctl ot0 1' 2>&1 | head -2
	ifconfig ot0 down; echo "down rc=$?"
	rmmod c41test; echo "rmmod c41test rc=$?"
fi
echo "=== lsmod"; lsmod
echo "=== net"; ls /sys/class/net
echo "=== pci"; for d in /sys/bus/pci/devices/*; do echo "$d $(cat $d/vendor) $(cat $d/device) driver=$(basename $(readlink $d/driver 2>/dev/null) 2>/dev/null)"; done
rmmod wlblob; echo "rmmod wlblob rc=$?"
rmmod c41shim; echo "rmmod c41shim rc=$?"
echo "=== done"
poweroff -f
EOF
chmod +x "$W/root/init"
(cd "$W/root" && find . | cpio -o -H newc 2>/dev/null > "$W/initrd.cpio")

timeout 120 qemu-system-arm -M virt -cpu cortex-a7 -smp 2 -m 2G -nographic -no-reboot \
	-kernel "$KB/zImage" -dtb "$W/test.dtb" -initrd "$W/initrd.cpio" \
	-append "console=ttyAMA0 mem=256M rdinit=/init panic=-1 bcmbca_vpci.powerup=0 $EXTRA" \
	</dev/null 2>&1 | tee "$W/boot.log" | grep -a -v '^\[ *[0-9.]*\] \(Booting\|CPU\|Memory\|Kernel\|rcu\|NET\|clocksource\|TCP\|UDP\|workingset\|squashfs\|jffs2\|io scheduler\|Serial\|NR_IRQS\|GIC\|sched_clock\|Calibrating\|pid_max\|Mount\|smp\|devtmpfs\|DMA\|SCSI\|usbcore\|pps\|PTP\|IP \|Freeing\|random\|Zone\|percpu\|Dentry\|Inode\|mem auto\|SLUB\|Console\|cacheinfo\|Setting\|ftrace\|thermal\|cpuidle\|bio\|vgaarb\|PCI\|pci\|OF:\|psci\|arch_timer\|Switch\|Built\|Unpack\|Trying\|Run \)' | tail -${LINES_OUT:-70}

# verdict (not with WITH_RADIO, where the stock probe is expected to crash)
if [ -z "$WITH_RADIO" ]; then
	if [ "$(tr -d '\r' < "$W/boot.log" | grep -a -c '^rc=0')" -ge 3 ] && ! grep -a -q -E 'Oops|BUG:|Unable to handle' "$W/boot.log"; then
		echo "WLSHIM-QEMU PASS"
	else
		echo "WLSHIM-QEMU FAIL: the three modules did not all load cleanly"; exit 1
	fi
fi
