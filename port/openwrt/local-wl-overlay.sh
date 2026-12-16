#!/bin/sh
# Put this router's own Wi-Fi driver into the OpenWrt image so that Wi-Fi
# comes up at boot:  c41shim.ko + wlblob.ko (from port/wlshim/build.sh) and
# the per-unit calibration file, loaded through /etc/modules.d.
#
#   port/openwrt/local-wl-overlay.sh [OPENWRT_DIR] [NVRAM_TXT]
#
# The files go to OPENWRT_DIR/files/ (OpenWrt's local overlay).  wlblob.ko
# is Broadcom's code from this router's firmware and the calibration file
# is specific to this unit: an image built with this overlay is for this
# router only.  Do not publish it.  "rm -r OPENWRT_DIR/files" undoes it.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
NV=${2:-$ROOT/out/tftp/nvram.txt}
[ -f "$OWRT/rules.mk" ] || { echo "$OWRT is not an OpenWrt tree"; exit 1; }
for f in "$ROOT/out/wlshim/c41shim.ko" "$ROOT/out/wlshim/wlblob.ko" "$NV"; do
	[ -f "$f" ] || { echo "missing $f (run port/wlshim/build.sh first)"; exit 1; }
done
KDIR=$(ls -d "$OWRT"/build_dir/target-*/linux-bcmbca_generic/linux-[0-9]* | head -1)
KVER=$(cat "$KDIR/include/config/kernel.release")
STRIP=$(ls "$OWRT"/staging_dir/toolchain-*/bin/*-strip | head -1)
F="$OWRT/files"
mkdir -p "$F/lib/modules/$KVER" "$F/lib/firmware/c41" "$F/etc/modules.d"
for m in c41shim wlblob; do
	"$STRIP" --strip-debug -o "$F/lib/modules/$KVER/$m.ko" "$ROOT/out/wlshim/$m.ko"
done
cp "$NV" "$F/lib/firmware/c41/nvram.txt"
# slot state records for rtax55-boot-stock
mkdir -p "$F/lib/upgrade"
python3 -I "$ROOT/tools/bcm_bootfs.py" seqtable "$F/lib/upgrade/rtax55-seqtable.bin"
# after 20-cfg80211-wl from bcmbca-wl-support
printf 'c41shim\nwlblob\n' > "$F/etc/modules.d/60-wl-shim"
ls -l "$F/lib/modules/$KVER" "$F/lib/firmware/c41" | awk 'NF>5{print $5, $NF}'
echo "overlay written to $F (kernel $KVER); rebuild the image"
