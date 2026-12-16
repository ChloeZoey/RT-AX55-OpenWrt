#!/bin/bash
# Take what the build needs out of ASUS's own firmware file and your
# router's calibration file.  Nothing is downloaded and nothing leaves
# your PC; the extracted files are Broadcom's and ASUS's and must not be
# published (stock/ is ignored by git for that reason).
#
#   tools/import-stock.sh FIRMWARE.w [CALIBRATION.nvm]
#
# FIRMWARE.w       RT-AX55 firmware 3.0.0.4.386_53370 from ASUS's support page
# CALIBRATION.nvm  /mnt/nvram/nvram.nvm copied from your router (see INSTALL.md).
#                  Without it Wi-Fi runs on board defaults: wrong MAC
#                  addresses and uncalibrated transmit power.
set -e -o pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
FW=$1; CAL=$2
TESTED=9805bcb9f0510190bf2d9f50ed4d5587cdffec3a88a1ac180b0b96670ec8c336
[ -f "$FW" ] || { sed -n '2,13p' "$0"; exit 1; }
command -v unsquashfs >/dev/null || { echo "unsquashfs not found: install squashfs-tools"; exit 1; }

sum=$(sha256sum "$FW" | cut -d' ' -f1)
if [ "$sum" != "$TESTED" ]; then
	echo "WARNING: this is not the firmware file the port was developed with"
	echo "         (3.0.0.4.386_53370).  The driver patching may fail or the"
	echo "         result may not work.  Press Enter to try anyway, Ctrl-C to stop."
	read -r _
fi

W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
python3 -I "$ROOT/tools/ubi_extract.py" "$FW" "$W/vol" > "$W/vols.txt"
[ -f "$W/vol/rootfs_ubifs.bin" ] && [ -f "$W/vol/filestruct_full.bin.bin" ] || {
	echo "could not find the root and boot volumes in $FW:"; cat "$W/vols.txt"; exit 1; }
unsquashfs -q -d "$W/sq" "$W/vol/rootfs_ubifs.bin" \
	'lib/modules/*/extra/*.ko' 'rom/etc/wlan/nvram/RT-AX55.nvm' >/dev/null

M=$ROOT/stock/rootfs/lib/modules/4.1.52/extra
mkdir -p "$M" "$ROOT/stock/rootfs/rom/etc/wlan/nvram" "$ROOT/stock/boot-volumes" "$ROOT/stock/device-info"
for m in wl hnd bcmlibs emf igs; do
	[ -f "$W/sq/lib/modules/4.1.52/extra/$m.ko" ] || { echo "$m.ko is not in this firmware (different kernel version?)"; exit 1; }
	cp "$W/sq/lib/modules/4.1.52/extra/$m.ko" "$M/"
done
cp "$W/sq/rom/etc/wlan/nvram/RT-AX55.nvm" "$ROOT/stock/rootfs/rom/etc/wlan/nvram/"
rm -f "$ROOT"/stock/boot-volumes/*filestruct_full.bin*
cp "$W/vol/filestruct_full.bin.bin" "$ROOT/stock/boot-volumes/filestruct_full.bin"
echo "driver modules and boot files imported from $(basename "$FW")"

if [ -n "$CAL" ]; then
	[ -f "$CAL" ] || { echo "$CAL not found"; exit 1; }
	if tr '\0' '\n' < "$CAL" | grep -q -E '^(sb/[01]/|[01]:)macaddr='; then
		cp "$CAL" "$ROOT/stock/device-info/nvram-misc1.nvm"
		echo "calibration imported ($(tr '\0' '\n' < "$CAL" | grep -c =) variables)"
	else
		echo "$CAL does not look like the router's nvram.nvm (no radio MAC address in it)"; exit 1
	fi
elif [ ! -f "$ROOT/stock/device-info/nvram-misc1.nvm" ]; then
	echo "NOTE: no calibration file given; Wi-Fi will use board defaults"
fi
