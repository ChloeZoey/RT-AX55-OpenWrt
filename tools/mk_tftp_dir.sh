#!/bin/bash
# Fill out/tftp/ with everything the bootloader can network-boot.
# The stock CFE runs ELF files ("r HOST:name.elf"); it loads but does not
# start the .lz container when it comes from the network.
#
#   tools/mk_tftp_dir.sh [OPENWRT_DIR]
set -e -o pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
D="$ROOT/out/tftp"; mkdir -p "$D"
# early bring-up kernels from port/build.sh, if they were built
for v in rt-ax55-phys:a rt-ax55-eth-phys:eth rt-ax55-dsa-phys:dsa rt-ax55-dsa-irq-phys:irq; do
	[ -f "$ROOT/out/${v%%:*}.elf" ] && cp "$ROOT/out/${v%%:*}.elf" "$D/${v##*:}.elf" || true
done
KB=$(ls -d "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic | head -1)
KDIR=$(ls -d "$KB"/linux-6.* | head -1)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for v in dsa:owrt wifi:wifi wifi-nopwr:wifinp ${EXTRA_DTS}; do
	dts=${v%%:*}; name=${v##*:}
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		-I "$KDIR/include" -I "$KDIR/arch/arm/boot/dts/broadcom" -I "$ROOT/port/dts" \
		"$ROOT/port/dts/bcm6755-asus-rt-ax55-$dts.dts" > "$T/$name.pp.dts"
	"$KDIR/scripts/dtc/dtc" -q -I dts -O dtb -o "$T/$name.dtb" "$T/$name.pp.dts"
	python3 "$ROOT/tools/mk_cfe_image.py" "$KB/zImage-initramfs" "$T/$name.dtb" "$T/$name" >/dev/null
	cp "$T/$name-phys.elf" "$D/$name.elf"
done
# installer: the RAM-booted system with firmware slot 2 writable
# flash: the kernel without a built-in root, taking its root from slot 2;
#        as an ELF for TFTP and as the vmlinux.lz the bootloader reads from flash
for v in install:inst flash:flash; do
	dts=${v%%:*}; name=${v##*:}
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
		-I "$KDIR/include" -I "$KDIR/arch/arm/boot/dts/broadcom" -I "$ROOT/port/dts" \
		"$ROOT/port/dts/bcm6755-asus-rt-ax55-$dts.dts" > "$T/$name.pp.dts"
	"$KDIR/scripts/dtc/dtc" -q -I dts -O dtb -o "$T/$name.dtb" "$T/$name.pp.dts"
done
python3 "$ROOT/tools/mk_cfe_image.py" "$KB/zImage-initramfs" "$T/inst.dtb" "$T/inst" >/dev/null
cp "$T/inst-phys.elf" "$D/inst.elf"
python3 "$ROOT/tools/mk_cfe_image.py" "$KB/zImage" "$T/flash.dtb" "$T/flash" >/dev/null
cp "$T/flash-phys.elf" "$D/flash.elf"
mkdir -p "$ROOT/out/install"
cp "$T/flash.lz" "$ROOT/out/install/vmlinux-flash.lz"
cp "$KB/root.squashfs" "$ROOT/out/install/root.squashfs"
chmod -R a+rX "$D"
ls -l "$D"
