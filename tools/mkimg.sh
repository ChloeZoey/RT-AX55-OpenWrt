#!/bin/bash
# mkimg.sh: put the current shim build into the OpenWrt image and refresh out/tftp
# OWRT=dir selects the OpenWrt tree (default ~/rt-ax55-openwrt)
cd "$(dirname "$0")/.."; D=${TMPDIR:-/tmp}; OWRT=${OWRT:-$HOME/rt-ax55-openwrt}
port/openwrt/local-wl-overlay.sh "$OWRT" > /dev/null || exit 1
(cd "$OWRT" && make -j$(nproc) > "$D/owrt-mkimg.log" 2>&1 < /dev/null) || { echo "image build failed, see $D/owrt-mkimg.log"; exit 1; }
tools/mk_tftp_dir.sh "$OWRT" > /dev/null 2>&1 || exit 1
tools/mk_sysupgrade.sh "$OWRT" > /dev/null 2>&1 || { echo "sysupgrade file not built"; exit 1; }
cp out/wlshim/c41shim.ko out/wlshim/wlblob.ko out/tftp/; chmod a+r out/tftp/*; echo "image ready"
