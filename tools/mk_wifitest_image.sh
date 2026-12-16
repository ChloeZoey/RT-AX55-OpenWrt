#!/bin/bash
# Build the Wi-Fi experiment network-boot image: the OpenWrt RAM image
# with the device tree that enables the virtual PCI host for the radios.
#
#   tools/mk_wifitest_image.sh [OPENWRT_DIR]
#
# Outputs in out/openwrt/: rt-ax55-wifitest-initramfs.lz (TFTP name wifi.lz)
#   and rt-ax55-wifi-nopwrtest-initramfs.lz (wifi-np.lz: no radio power-up)
set -e -o pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
KB=$(ls -d "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic | head -1)
KDIR=$(ls -d "$KB"/linux-6.* | head -1)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
for v in wifi wifi-nopwr; do
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		-I "$KDIR/include" -I "$KDIR/arch/arm/boot/dts/broadcom" -I "$ROOT/port/dts" \
		"$ROOT/port/dts/bcm6755-asus-rt-ax55-$v.dts" > "$T/$v.pp.dts"
	"$KDIR/scripts/dtc/dtc" -q -I dts -O dtb -o "$T/$v.dtb" "$T/$v.pp.dts"
	cat "$KB/zImage-initramfs" "$T/$v.dtb" > "$T/k"
	python3 "$ROOT/port/openwrt/target/linux/bcmbca/image/cfe-lz.py" "$T/k" \
		"$ROOT/out/openwrt/rt-ax55-${v}test-initramfs.lz"
done
ls -l "$ROOT"/out/openwrt/rt-ax55-wifi*test-initramfs.lz
