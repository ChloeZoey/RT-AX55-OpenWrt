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
# The OpenWrt versions this revision was built and tested with.  Changing
# them is how security updates arrive (docs/updating.md); build.sh moves an
# existing tree to them and rebuilds it from scratch.
OPENWRT_COMMIT=5e5b4b3dbeaef80b9eddaf3079f7b99f0d2a605f
FEED_PACKAGES=2404ffb92ef3bc0aee45b434369a4a686f2a3af4
FEED_LUCI=98ab475989e5a98c80e650d1594765e5063ac0f8
PINS="$OPENWRT_COMMIT $FEED_PACKAGES $FEED_LUCI"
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

feeds_conf() {
	printf 'src-git packages https://git.openwrt.org/feed/packages.git^%s\nsrc-git luci https://git.openwrt.org/project/luci.git^%s\n' \
		"$FEED_PACKAGES" "$FEED_LUCI" > "$OWRT/feeds.conf"
}
FULL=
if [ ! -f "$OWRT/rules.mk" ]; then
	say "Downloading OpenWrt into $OWRT"
	git clone https://github.com/openwrt/openwrt.git "$OWRT" >> "$LOG" 2>&1
	git -C "$OWRT" checkout -q "$OPENWRT_COMMIT"
	feeds_conf; echo "$PINS" > "$OWRT/.rtax55-pins"
elif [ "$(git -C "$OWRT" rev-parse HEAD)" = "$OPENWRT_COMMIT" ] && [ ! -f "$OWRT/.rtax55-pins" ] && [ -d "$OWRT/feeds/luci" ]; then
	echo "$PINS" > "$OWRT/.rtax55-pins"	# tree from before this file existed
elif [ "$(cat "$OWRT/.rtax55-pins" 2>/dev/null)" != "$PINS" ] || [ "$(git -C "$OWRT" rev-parse HEAD)" != "$OPENWRT_COMMIT" ]; then
	say "Updating OpenWrt in $OWRT to the versions of this release (everything is rebuilt: one to two hours)"
	git -C "$OWRT" fetch -q origin >> "$LOG" 2>&1 || die "could not download the OpenWrt update, see $LOG"
	git -C "$OWRT" checkout -q "$OPENWRT_COMMIT" >> "$LOG" 2>&1 || die "could not switch $OWRT to the new version (local changes in that tree?), see $LOG"
	# old kernel, toolchain and package builds must not be picked up
	make -C "$OWRT" dirclean >> "$LOG" 2>&1 || true
	rm -rf "$OWRT/files" "$OWRT/.config" "$OWRT/tmp"
	feeds_conf
	(cd "$OWRT" && ./scripts/feeds update -a && ./scripts/feeds install -a) >> "$LOG" 2>&1 || die "updating the package feeds failed, see $LOG"
	echo "$PINS" > "$OWRT/.rtax55-pins"
	FULL=1
fi
if [ ! -d "$OWRT/feeds/luci" ]; then
	say "Fetching the package feeds"
	(cd "$OWRT" && ./scripts/feeds update -a && ./scripts/feeds install -a) >> "$LOG" 2>&1
fi

say "Adding the RT-AX55 port to the OpenWrt tree"
"$ROOT/port/openwrt/sync.sh" "$OWRT" >> "$LOG"
"$ROOT/tools/check-akm-edit.sh" "$OWRT" >> "$LOG" 2>&1 || die "OpenWrt's Wi-Fi script changed and the port's mixed-mode fix no longer fits it (see $LOG). This needs a fix in the port; please report it."
if [ ! -f "$OWRT/.config" ] || ! grep -q '^CONFIG_TARGET_bcmbca_generic_DEVICE_asus_rt-ax55=y' "$OWRT/.config"; then
	cp "$ROOT/port/openwrt/diffconfig" "$OWRT/.config"
	make -C "$OWRT" defconfig >> "$LOG" 2>&1
fi

if [ -n "$FULL" ] || ! ls "$OWRT"/build_dir/target-arm_*/linux-bcmbca_generic/symvers/mac80211.symvers >/dev/null 2>&1; then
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
echo "RT-AX55 port version: $("$ROOT/tools/version.sh")"
echo "Next: ./install.sh  (INSTALL.md, step 4)"
