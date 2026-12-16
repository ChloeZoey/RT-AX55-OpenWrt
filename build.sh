#!/bin/bash
# Build OpenWrt for the ASUS RT-AX55 from scratch.
#
#   ./build.sh
#
# Before the first run:  tools/import-stock.sh FIRMWARE.w CALIBRATION.nvm
# (see INSTALL.md).  The first run downloads and compiles OpenWrt, which
# takes one to two hours and about 15 GB; later runs take minutes.
#
# Result:  out/install/rt-ax55-sysupgrade.bin   the firmware image
#          out/tftp/                             files for the installer
# Both contain Broadcom's Wi-Fi driver and ASUS's boot loader stage taken
# from your firmware file: they are for your own router, do not publish them.
#
# OWRT=dir   where the OpenWrt tree lives (default ~/rt-ax55-openwrt; the
#            path must not contain spaces)
set -e -o pipefail
ROOT=$(cd "$(dirname "$0")" && pwd)
OWRT=${OWRT:-$HOME/rt-ax55-openwrt}
OPENWRT_COMMIT=8e9e284c88457c131d172d5bf57aa2b176affc64
FEED_PACKAGES=e33b91d7d0e47d646b9eabe930bfbfd885ba88ec
FEED_LUCI=c6f2c57fa2fb3e92418f4b531c874040f431e49a
LOG=$ROOT/out/build.log
export OWRT

say() { printf '\n== %s\n' "$*"; }
die() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

case "$OWRT" in *" "*) die "OWRT ($OWRT) must not contain spaces";; esac
for t in git make gcc g++ python3 unsquashfs cpp rsync wget unzip; do
	command -v $t >/dev/null || die "'$t' is not installed. Install OpenWrt's build requirements first: https://openwrt.org/docs/guide-developer/toolchain/install-buildsystem"
done
M=$ROOT/stock/rootfs/lib/modules/4.1.52/extra
[ -f "$M/wl.ko" ] && ls "$ROOT"/stock/boot-volumes/*filestruct_full.bin* >/dev/null 2>&1 || \
	die "the vendor files are missing. Run first: tools/import-stock.sh FIRMWARE.w CALIBRATION.nvm"
[ -f "$ROOT/stock/device-info/nvram-misc1.nvm" ] || \
	echo "NOTE: no calibration file imported; the router will read its own at start-up"
mkdir -p "$ROOT/out"; : > "$LOG"

if [ ! -f "$OWRT/rules.mk" ]; then
	say "Downloading OpenWrt into $OWRT"
	git clone https://github.com/openwrt/openwrt.git "$OWRT" >> "$LOG" 2>&1
	git -C "$OWRT" checkout -q "$OPENWRT_COMMIT"
	printf 'src-git packages https://git.openwrt.org/feed/packages.git^%s\nsrc-git luci https://git.openwrt.org/project/luci.git^%s\n' \
		"$FEED_PACKAGES" "$FEED_LUCI" > "$OWRT/feeds.conf"
fi
if [ ! -d "$OWRT/feeds/luci" ]; then
	say "Fetching the package feeds"
	(cd "$OWRT" && ./scripts/feeds update -a && ./scripts/feeds install -a) >> "$LOG" 2>&1
fi

say "Adding the RT-AX55 port to the OpenWrt tree"
"$ROOT/port/openwrt/sync.sh" "$OWRT" >> "$LOG"
if [ ! -f "$OWRT/.config" ] || ! grep -q '^CONFIG_TARGET_bcmbca_generic_DEVICE_asus_rt-ax55=y' "$OWRT/.config"; then
	cp "$ROOT/port/openwrt/diffconfig" "$OWRT/.config"
	make -C "$OWRT" defconfig >> "$LOG" 2>&1
fi

if ! ls "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic/symvers/mac80211.symvers >/dev/null 2>&1; then
	say "Compiling OpenWrt (first time: one to two hours). Progress: tail -f $LOG"
	rm -rf "$OWRT/files"
	make -C "$OWRT" -j"$(nproc)" download >> "$LOG" 2>&1 < /dev/null || die "downloading sources failed, see $LOG"
	make -C "$OWRT" -j"$(nproc)" >> "$LOG" 2>&1 < /dev/null || die "the OpenWrt build failed, see $LOG"
fi

say "Building the Wi-Fi compatibility layer around your router's driver"
"$ROOT/port/wlshim/build.sh" "$OWRT" >> "$LOG" 2>&1 || die "the Wi-Fi layer did not build, see $LOG"
[ -f "$ROOT/out/wlshim/wlblob.ko" ] || die "the Wi-Fi layer did not build, see $LOG"

say "Building the firmware image"
mkdir -p "$ROOT/out/tftp"
cp "$ROOT/out/wlshim/nvram.txt" "$ROOT/out/tftp/nvram.txt"
TMPDIR=$ROOT/out "$ROOT/tools/mkimg.sh" >> "$LOG" 2>&1 || die "the image build failed, see $LOG and $ROOT/out/owrt-mkimg.log"
cp "$ROOT/out/install/rt-ax55-sysupgrade.bin" "$ROOT/port/initramfs/slot-install" "$ROOT/port/initramfs/first-install" "$ROOT/out/tftp/"
cp "$ROOT/out/install/root.squashfs" "$ROOT/out/install/filestruct.bin" "$ROOT/out/install/seqtable.bin" "$ROOT/out/tftp/"
chmod -R a+rX "$ROOT/out/tftp"

say "Done"
ls -l "$ROOT/out/install/rt-ax55-sysupgrade.bin"
echo "Next: ./install.sh  (INSTALL.md, step 4)"
