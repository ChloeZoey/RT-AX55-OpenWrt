#!/bin/bash
# bootvar.sh LOG "uci commands": fresh boot of the self-contained image, then out/tftp/var.sh
cd "$(dirname "$0")/.."; L=$1; C="python3 tools/cfe-console.py"
timeout 300 tools/rtboot.sh wifi "$L" 70 > /dev/null || { echo "boot failed"; exit 1; }
$C send "$L" 3 "" "dmesg -n 1; nft flush ruleset; { ifconfig wan 192.168.1.2 up 2>/dev/null || ifconfig eth0 192.168.1.2 up; }; sleep 3; cd /tmp" > /dev/null
S=$(stat -c %s "$L"); printf '%s\n' "$2" > out/tftp/var.arg; chmod a+r out/tftp/var.arg
$C send "$L" ${WAIT:-150} "for f in getwl.sh var.sh var.arg ${EXTRA}; do tftp -g -r \$f 192.168.1.100; done; sh var.sh \"\$(cat var.arg)\" 2>&1 | grep -E 'first up|after down'" > /dev/null
tail -c +$((S+1)) "$L" | tr -d '\r' | grep -a -E '^(first up|after down)' | cut -c1-200
