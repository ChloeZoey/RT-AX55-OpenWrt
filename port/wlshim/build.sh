#!/bin/bash
# Build c41shim.ko (GPL compatibility layer) and wlblob.ko (the router's
# own stock WLAN driver objects, relinked) against the OpenWrt kernel.
#
#   port/wlshim/build.sh [OPENWRT_DIR]
#
# Inputs:  stock/rootfs/lib/modules/4.1.52/extra/{wl,hnd,bcmlibs,emf,igs}.ko
#          (extract with tools/ubi_extract.py + unsquashfs from your backup)
# Outputs: out/wlshim/c41shim.ko, out/wlshim/wlblob.ko
#
# wlblob.ko contains Broadcom's proprietary code from your router's
# firmware.  Keep it on your own devices; do not publish it.
set -e -o pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
BUILD=${BUILD:-$HOME/rt-ax55-wlshim-build}      # must not contain spaces
TC=$(ls -d "$OWRT"/staging_dir/toolchain-arm_* | head -1)
KDIR=$(ls -d "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic/linux-6.* | head -1)
CROSS=$TC/bin/arm-openwrt-linux-muslgnueabi-
MODS=$ROOT/stock/rootfs/lib/modules/4.1.52/extra
export STAGING_DIR=$TC

# OpenWrt's image step leaves the kernel tree without its symbol table
if [ ! -f "$KDIR/Module.symvers" ]; then
	echo "building kernel modules for Module.symvers ..."
	make -C "$OWRT" -j"$(nproc)" target/linux/compile > /dev/null
fi

rm -rf "$BUILD"; mkdir -p "$BUILD/blob"
python3 "$HERE/blob/prepare.py" --cross "$CROSS" --out "$BUILD/blob" \
	"$MODS/wl.ko" "$MODS/hnd.ko" "$MODS/bcmlibs.ko" "$MODS/emf.ko" "$MODS/igs.ko"
cp "$HERE"/shim/*.c "$HERE"/shim/*.h "$HERE/shim/Kbuild" "$BUILD/"
# prebuilt objects: kbuild wants the .o in place plus a (blank) .cmd file
for f in "$BUILD"/blob/*_blob.o_shipped; do
	b=$(basename "$f" _shipped)
	cp "$f" "$BUILD/$b"
	: > "$BUILD/.$b.cmd"
done

# Optional self-test driver, built against the vendor 4.1 headers.
# K41 = work directory of k41/setup.sh.
if [ -n "$K41" ] && [ -x "$K41/k41gen/k41cc.sh" ]; then
	K41_OPT="-O2 -g0 -fno-stack-protector -fno-delete-null-pointer-checks -fomit-frame-pointer" \
		"$K41/k41gen/k41cc.sh" -c "$HERE/test/c41test.c" -o "$BUILD/blob/c41test.ko" \
		'-DKBUILD_MODNAME="c41test"'
	mkdir -p "$BUILD/tblob"
	python3 "$HERE/blob/prepare.py" --cross "$CROSS" --out "$BUILD/tblob" "$BUILD/blob/c41test.ko"
	cp "$BUILD/tblob/c41test_blob.o_shipped" "$BUILD/c41test_blob.o"
	: > "$BUILD/.c41test_blob.o.cmd"
	cp "$HERE/test/c41test_glue.c" "$BUILD/"
	printf 'obj-m += c41test.o\nc41test-y := c41test_glue.o c41test_blob.o\n' >> "$BUILD/Kbuild"
	"${CROSS}gcc" -static -O2 -o "$BUILD/otioctl" "$HERE/test/otioctl.c"
fi

# cfg80211 is provided by OpenWrt's backports package (kmod-cfg80211)
BPINC=$(ls -d "$OWRT"/staging_dir/target-arm_*/usr/include | head -1)
BPSYM=$(ls "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic/symvers/mac80211.symvers 2>/dev/null | head -1)
if [ ! -f "$BPINC/mac80211/net/cfg80211.h" ] || [ -z "$BPSYM" ]; then
	echo "kmod-cfg80211 is not built in $OWRT (enable it and run make)"; exit 1
fi
make -C "$KDIR" M="$BUILD" ARCH=arm CROSS_COMPILE="$CROSS" C41_BACKPORT_INC="$BPINC" \
	KBUILD_EXTRA_SYMBOLS="$BPSYM" modules 2>&1 | tee "$BUILD/build.log" | \
	grep -E 'error|warning: |undefined|ERROR|LD \[M\]' || true

# every c41_ symbol the objects need must be provided by the shim
"${CROSS}nm" "$BUILD/wlblob.ko" | awk '$1=="U"{print $2}' | sort > "$BUILD/wlblob.undef"
"${CROSS}nm" "$BUILD/c41shim.ko" | awk '$2 ~ /^[TDBR]$/ && $3 ~ /^c41_/{print $3}' | sort > "$BUILD/c41.defined"
missing=$(grep '^c41_' "$BUILD/wlblob.undef" | comm -23 - "$BUILD/c41.defined" || true)
if [ -n "$missing" ]; then
	echo "shim is missing:"; echo "$missing"; exit 1
fi
mkdir -p "$ROOT/out/wlshim"
cp "$BUILD/c41shim.ko" "$BUILD/wlblob.ko" "$ROOT/out/wlshim/"
[ -f "$BUILD/c41test.ko" ] && cp "$BUILD/c41test.ko" "$BUILD/otioctl" "$ROOT/out/wlshim/"
ls -l "$ROOT/out/wlshim/"

# Board NVRAM defaults shipped in the stock root filesystem, one per line.
NVM=$ROOT/stock/rootfs/rom/etc/wlan/nvram/RT-AX55.nvm
UNIT=$ROOT/stock/device-info/nvram-misc1.nvm
if [ -f "$UNIT" ]; then
	# this unit's own file from the manufacturing partition (calibration, MACs)
	{ echo "# from this unit's manufacturing partition (misc1, nvram.nvm)"
	  tr '\0' '\n' < "$UNIT" | grep '='; } > "$ROOT/out/wlshim/nvram.txt"
elif [ -f "$NVM" ]; then
	{ echo "# from the stock firmware's /rom/etc/wlan/nvram/RT-AX55.nvm (board defaults, not this unit's calibration)"
	  tr '\0' '\n' < "$NVM" | grep '='; } > "$ROOT/out/wlshim/nvram.txt"
fi
