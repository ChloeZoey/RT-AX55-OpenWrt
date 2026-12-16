#!/bin/sh
# Build-time check: does the edit that wl-akm.defaults makes on the router
# still match OpenWrt's Wi-Fi script?  If OpenWrt changes that script the
# edit silently does nothing and WPA2/WPA3 mixed mode breaks (see the
# comment in wl-akm.defaults).
#
#   tools/check-akm-edit.sh OPENWRT_DIR [IFACE_UC_FILE]
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
D="$ROOT/port/openwrt/package/bcmbca-wl-support/files/wl-akm.defaults"
SRC=${2:-$1/package/network/config/wifi-scripts/files-ucode/usr/share/ucode/wifi/iface.uc}
[ -f "$SRC" ] || { echo "AKM CHECK FAILED: $SRC not found (the script moved?)"; exit 1; }
T=$(mktemp); trap 'rm -f "$T"' EXIT
cp "$SRC" "$T"
# run the very sed line of the defaults script on the copy
f=$T; eval "$(grep '^sed -i' "$D")"
blk() { sed -n "/case 'psk-sae':/,/break;/p" "$1"; }
if cmp -s "$SRC" "$T"; then
	echo "AKM CHECK FAILED: the edit in wl-akm.defaults no longer changes iface.uc"; exit 1
fi
if blk "$T" | grep -q 'WPA-PSK-SHA256'; then
	echo "AKM CHECK FAILED: WPA-PSK-SHA256 is still in the mixed-mode suite list after the edit"; exit 1
fi
blk "$T" | grep -q 'SAE' && blk "$T" | grep -q 'WPA-PSK' || { echo "AKM CHECK FAILED: mixed mode no longer lists SAE and WPA-PSK"; exit 1; }
[ "$(( $(wc -l < "$SRC") - $(wc -l < "$T") ))" = 2 ] || { echo "AKM CHECK FAILED: the edit removed an unexpected number of lines"; exit 1; }
echo "akm edit: still matches"
