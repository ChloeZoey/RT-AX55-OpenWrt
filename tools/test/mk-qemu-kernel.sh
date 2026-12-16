#!/bin/bash
# Build the kernel that the *-qemu.sh flash tests boot: the port's own
# OpenWrt kernel plus the NAND simulator, with the OpenWrt root filesystem
# built in as its initramfs (that is where the UBI tools come from).
#
#   tools/test/mk-qemu-kernel.sh [OPENWRT_DIR] [OUTPUT_DIR]
#
# Defaults: ~/rt-ax55-openwrt and ~/rt-ax55-qemu-kernel.  Run ./build.sh
# first.  Takes a few minutes and about 2 GB.
set -e
OWRT=${1:-${OWRT:-$HOME/rt-ax55-openwrt}}
Q=${2:-$HOME/rt-ax55-qemu-kernel}
VER=$(sed -n 's/^KERNEL_PATCHVER:=//p' "$OWRT/target/linux/bcmbca/Makefile")$(sed -n 's/^LINUX_VERSION-.* = //p' "$OWRT"/target/linux/generic/kernel-*)
TB=$(ls -d "$OWRT"/build_dir/target-arm_*_musl_eabi)
KB=$TB/linux-bcmbca_generic
KDIR=$KB/linux-$VER
TC=$(ls -d "$OWRT"/staging_dir/toolchain-arm_*)
[ -d "$KDIR" ] && [ -d "$TB/root-bcmbca" ] || { echo "no built kernel $VER / root filesystem in $OWRT: run ./build.sh first"; exit 1; }
export STAGING_DIR=$TC
CROSS=$TC/bin/arm-openwrt-linux-muslgnueabi-
rm -rf "$Q"; mkdir -p "$Q"
rsync -a --exclude='*.o' --exclude='*.ko' --exclude='*.a' --exclude='.*.cmd' --exclude='/vmlinux*' "$KDIR/" "$Q/"
cd "$Q"
./scripts/config -e MTD_RAW_NAND -e MTD_NAND_ECC_SW_HAMMING -e MTD_NAND_NANDSIM \
	--set-str INITRAMFS_SOURCE "$TB/root-bcmbca $KB/linux-$VER.init-cpio-list $OWRT/target/linux/generic/image/initramfs-base-files.txt"
make ARCH=arm CROSS_COMPILE="$CROSS" olddefconfig > build.log 2>&1
make ARCH=arm CROSS_COMPILE="$CROSS" -j"$(nproc)" zImage >> build.log 2>&1 || { echo "kernel build failed, see $Q/build.log"; exit 1; }
ls -l "$Q/arch/arm/boot/zImage"
echo "test kernel $VER ready in $Q"
