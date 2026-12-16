#!/bin/bash
# Builds the RT-AX55 bring-up kernel. The kernel build system rejects paths with
# spaces, so the tree lives in $BUILD (default ~/rt-ax55-build), outside the project.
set -e
PORT="$(cd "$(dirname "$0")" && pwd)"; PROJ="$(dirname "$PORT")"
KVER=6.12.121; BUILD="${BUILD:-$HOME/rt-ax55-build}"; K="$BUILD/linux-$KVER"
export ARCH=arm CROSS_COMPILE=arm-linux-gnu-
mkdir -p "$BUILD/initramfs"
[ -d "$K" ] || tar -C "$BUILD" -xf "$PROJ/dl/linux-$KVER.tar.xz"
cp "$PORT/initramfs/init" "$PORT/initramfs/slot-install" "$PROJ/dl/busybox-armv7l" "$BUILD/initramfs/"
sed "s|@DIR@|$BUILD/initramfs|g" "$PORT/initramfs/cpio.list.in" > "$BUILD/initramfs/cpio.list"
cp "$PORT"/dts/*.dts "$K/arch/arm/boot/dts/broadcom/"
grep -q rt-ax55-dsa-irq "$K/arch/arm/boot/dts/broadcom/Makefile" || \
  sed -i 's|^\tbcm947622.dtb \\|\tbcm947622.dtb \\\n\tbcm6755-asus-rt-ax55.dtb \\\n\tbcm6755-asus-rt-ax55-eth.dtb \\\n\tbcm6755-asus-rt-ax55-dsa.dtb \\\n\tbcm6755-asus-rt-ax55-dsa-irq.dtb \\|' "$K/arch/arm/boot/dts/broadcom/Makefile"
# out-of-tree drivers: copied in on every build, hooked into Kconfig/Makefile once
B="$K/drivers/net/ethernet/broadcom"
cp "$PORT/drivers/bcmbca_sysport.c" "$B/"
grep -q BCMBCA_SYSPORT "$B/Makefile" || echo 'obj-$(CONFIG_BCMBCA_SYSPORT) += bcmbca_sysport.o' >> "$B/Makefile"
grep -q BCMBCA_SYSPORT "$B/Kconfig" || sed -i '0,/^config SYSTEMPORT/s//config BCMBCA_SYSPORT\n\ttristate "Broadcom BCA SYSTEMPORT v2.0 (BCM47622\/BCM6755)"\n\tdepends on ARCH_BCMBCA || COMPILE_TEST\n\tselect PHYLIB\n\tselect MFD_SYSCON\n\tselect FIXED_PHY\n\thelp\n\t  Ethernet MAC found in BCM47622-family SoCs.\n\nconfig SYSTEMPORT/' "$B/Kconfig"
B="$K/drivers/pci/controller"
cp "$PORT/drivers/bcmbca_vpci.c" "$B/"
grep -q BCMBCA_VPCI "$B/Makefile" || echo 'obj-$(CONFIG_BCMBCA_VPCI) += bcmbca_vpci.o' >> "$B/Makefile"
grep -q BCMBCA_VPCI "$B/Kconfig" || sed -i '0,/^config PCI_HOST_COMMON/s//config BCMBCA_VPCI\n\ttristate "Broadcom BCA virtual PCI host for on-chip WLAN (BCM47622\/BCM6755)"\n\tdepends on ARCH_BCMBCA || COMPILE_TEST\n\tdepends on OF\n\thelp\n\t  Presents the on-chip WLAN cores as PCI devices.\n\nconfig PCI_HOST_COMMON/' "$B/Kconfig"
for p in "$PORT"/patches/*.patch; do [ -e "$p" ] || continue
  patch -d "$K" -p1 -N -s --dry-run < "$p" >/dev/null 2>&1 && patch -d "$K" -p1 -N -s < "$p" && echo "applied $(basename "$p")"; done
sed "s|@DIR@|$BUILD/initramfs|g" "$PORT/config/rt-ax55.fragment" > "$BUILD/fragment"
cd "$K"
make -s multi_v7_defconfig
./scripts/kconfig/merge_config.sh -m .config "$BUILD/fragment" >/dev/null
make -s olddefconfig
for o in $(grep -v "^#" "$BUILD/fragment" | sed "s/=.*//"); do grep -q "^$o=" .config || echo "config not applied: $o"; done
make -s -j"$(nproc)" zImage vmlinux broadcom/bcm6755-asus-rt-ax55.dtb broadcom/bcm6755-asus-rt-ax55-eth.dtb broadcom/bcm6755-asus-rt-ax55-dsa.dtb broadcom/bcm6755-asus-rt-ax55-dsa-irq.dtb
mkdir -p "$PROJ/out"
cp arch/arm/boot/zImage vmlinux arch/arm/boot/dts/broadcom/bcm6755-asus-rt-ax55*.dtb "$PROJ/out/"
for n in bcm6755-asus-rt-ax55 bcm6755-asus-rt-ax55-eth bcm6755-asus-rt-ax55-dsa bcm6755-asus-rt-ax55-dsa-irq; do
  python3 "$PROJ/tools/mk_cfe_image.py" "$PROJ/out/zImage" "$PROJ/out/$n.dtb" "$PROJ/out/${n#bcm6755-asus-}"
done
