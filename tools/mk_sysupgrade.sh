#!/bin/bash
# Build the sysupgrade file for the RT-AX55 from out/install.
#
#   tools/mk_sysupgrade.sh [OPENWRT_DIR]
#
# Needs out/install/vmlinux-flash.lz and root.squashfs (tools/mkimg.sh).
# The result, out/install/rt-ax55-sysupgrade.bin, holds the vendor's
# second-stage bootloader from this unit's flash backup and (through the
# root) the vendor Wi-Fi driver: for this router only, never to be published.
# On the router:  sysupgrade /tmp/rt-ax55-sysupgrade.bin   (-n: drop settings)
set -e -o pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OWRT=${1:-$HOME/rt-ax55-openwrt}
I=$ROOT/out/install
B=asus_rt-ax55
"$ROOT/tools/mk_slot_files.sh" "$I/vmlinux-flash.lz" 9 > /dev/null
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
D=$T/sysupgrade-$B; mkdir "$D"
echo "BOARD=$B" > "$D/CONTROL"
cp "$I/filestruct.bin" "$D/kernel"
cp "$I/root.squashfs" "$D/root"
# slot state for every sequence number; the router picks the two it needs
# from the vendor slot's own number (see lib/upgrade/platform.sh)
python3 -I "$ROOT/tools/bcm_bootfs.py" seqtable "$D/seqtable"
cp "$D/seqtable" "$I/seqtable.bin"
# LEGACY_SEQ=N: also add the fixed records (N and N-2) that the first
# version of platform.sh looked for; only needed to upgrade a router that
# still runs that version.
if [ -n "$LEGACY_SEQ" ]; then
	python3 -I "$ROOT/tools/bcm_bootfs.py" metadata "$D/metadata" "$LEGACY_SEQ" > /dev/null
	python3 -I "$ROOT/tools/bcm_bootfs.py" metadata "$D/metadata-low" $((LEGACY_SEQ - 2)) > /dev/null
fi
O=$I/rt-ax55-sysupgrade.bin
(cd "$T" && tar --sort=name --owner=0 --group=0 --numeric-owner -cf "$O" sysupgrade-$B)
echo '{ "metadata_version": "1.1", "compat_version": "1.0", "supported_devices": ["asus,rt-ax55"], "version": { "release": "SNAPSHOT", "date": "'$(date +%Y%m%d%H%M%S)'", "dist": "OpenWrt", "target": "bcmbca/generic", "board": "'$B'" } }' \
	| "$OWRT/staging_dir/host/bin/fwtool" -I - "$O"
ls -l "$O"; md5sum "$O"
