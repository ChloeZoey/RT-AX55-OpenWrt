#!/bin/sh
# Build the two files slot-install needs, from the user's own flash backup
# (for the stock second-stage bootloader and device trees) plus a kernel image.
#   tools/mk_slot_files.sh KERNEL.lz SEQ [OUTDIR]
# SEQ must be higher than the other slot's sequence number (stock: 008 and 007).
set -e
P=$(cd "$(dirname "$0")/.." && pwd); K=$1; SEQ=$2; O=${3:-$P/out/install}
[ -f "$K" ] && [ -n "$SEQ" ] || { sed -n '2,5p' "$0"; exit 1; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
V=$(find "$P/stock/boot-volumes" -name '*filestruct_full.bin*' | head -1)
[ -f "$V" ] || { echo "stock/boot-volumes/filestruct_full.bin not found"; exit 1; }
python3 -I "$P/tools/bcm_bootfs.py" extract "$V" "$W" >/dev/null
mkdir -p "$O"
python3 -I "$P/tools/bcm_bootfs.py" build "$O/filestruct.bin" \
	947622.dtb="$W/947622.dtb" 96755REF1.dtb="$W/96755REF1.dtb" 96755REF2.dtb="$W/96755REF2.dtb" \
	cferam.000="$W/cferam.000" vmlinux.lz="$K"
python3 -I "$P/tools/bcm_bootfs.py" metadata "$O/METADATA.bin" "$SEQ"
python3 -I "$P/tools/bcm_bootfs.py" verify "$O/filestruct.bin" | tail -1
ls -l "$O"
