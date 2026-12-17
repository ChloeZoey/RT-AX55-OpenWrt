#!/bin/sh
# Copy the bcmbca target and support package into an OpenWrt checkout (default ~/rt-ax55-openwrt).
# The device trees and the Ethernet driver are taken from port/dts and
# port/drivers so there is one copy of each.
#   port/openwrt/sync.sh [OPENWRT_DIR]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PORT=$(dirname "$HERE")
OWRT=${1:-$HOME/rt-ax55-openwrt}
T="$OWRT/target/linux/bcmbca"
[ -f "$OWRT/rules.mk" ] || { echo "$OWRT is not an OpenWrt tree"; exit 1; }

mkdir -p "$T/files/arch/arm/boot/dts/broadcom" "$T/files/drivers/net/ethernet/broadcom" "$T/files/drivers/pci/controller"
cp -r "$HERE/target/linux/bcmbca/." "$T/"
# files this port no longer has
rm -f "$T/base-files/etc/uci-defaults/61-rtax55-wan-name"
cp "$PORT"/dts/bcm6755-asus-rt-ax55*.dts "$T/files/arch/arm/boot/dts/broadcom/"
cp "$PORT/drivers/bcmbca_sysport.c" "$T/files/drivers/net/ethernet/broadcom/"
cp "$PORT/drivers/bcmbca_vpci.c" "$T/files/drivers/pci/controller/"
rm -rf "$OWRT/package/kernel/bcmbca-wl-support"
cp -r "$HERE/package/bcmbca-wl-support" "$OWRT/package/kernel/"
# this port's own version, shown in LuCI and at login (tools/version.sh)
"$PORT/../tools/version.sh" release > "$T/base-files/etc/rtax55-release"
# OpenWrt stamps every file in the image with one time, normally that of
# its own last commit, and LuCI tells browsers to reload its scripts when
# the time of the package database changes.  Use the port's commit time, or
# a browser keeps showing the previous build's pages after an upgrade.
"$PORT/../tools/version.sh" epoch > "$OWRT/version.date"
echo "synced to $T ($("$PORT/../tools/version.sh"))"
