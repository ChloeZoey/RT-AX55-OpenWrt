#!/bin/bash
# wifirun.sh LOG [IMAGE] [SHIM_ARGS]: reboot into the Wi-Fi experiment image,
# fetch the modules by TFTP and load them.  Serial + file server must be up.
cd "$(dirname "$0")/.."
L=$1; IMG=${2:-wifi}; ARGS=${3:-debug=1}
C="python3 tools/cfe-console.py"
tools/rtboot.sh "$IMG" "$L" 50 >/dev/null || { echo "boot failed; nothing sent"; exit 1; }
grep -aq "Please press Enter" "$L" || { echo "OpenWrt did not come up"; exit 1; }
$C send "$L" 3 "" "nft flush ruleset; { ifconfig wan 192.168.1.2 up 2>/dev/null || ifconfig eth0 192.168.1.2 up; }; sleep 3; cd /tmp" >/dev/null || { echo "machine reset during setup"; exit 3; }
$C send "$L" 12 "for f in c41shim.ko wlblob.ko nvram.txt; do tftp -g -r \$f 192.168.1.100; done; mkdir -p /lib/firmware/c41; cp nvram.txt /lib/firmware/c41/; ls -l /tmp/wlblob.ko" >/dev/null || { echo "machine reset during setup"; exit 3; }
$C send "$L" 8 "mkdir -p /tmp/s; cd /tmp/s; for f in wl ld-linux.so.3 libc.so.6 librt.so.1 libpthread.so.0; do tftp -g -r \$f 192.168.1.100; done; chmod +x wl ld-linux.so.3; printf '#!/bin/sh\\nexec /tmp/s/ld-linux.so.3 --library-path /tmp/s /tmp/s/wl \"\$@\"\\n' > /tmp/wl; chmod +x /tmp/wl; cd /tmp" >/dev/null || { echo "machine reset during setup"; exit 3; }
S=$(stat -c %s "$L")
$C send "$L" ${WAIT:-30} "dmesg -n 8; modprobe cfg80211; insmod /tmp/c41shim.ko $ARGS; insmod /tmp/wlblob.ko; echo rc=\$?"; R=$?
[ "$R" = 3 ] || $C send "$L" 2 "dmesg -n 1"
tail -c +$((S+1)) "$L" | tr -d '\r' | sed 's/\x1b\[[0-9;]*m//g' | cut -c1-200
[ "$R" = 3 ] && echo "RESET during module load; held at bootloader"
exit ${R:-0}
