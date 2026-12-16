#!/bin/bash
# Guided first installation of OpenWrt on an ASUS RT-AX55 over the serial
# console.  Run ./build.sh first.  See INSTALL.md for the wiring.
#
#   ./install.sh
#
# TTY=/dev/ttyUSB0   serial adapter (default /dev/ttyUSB0)
#
# What it does, in order, asking before each step that matters:
#   1. stops the router's bootloader when you switch the router on
#   2. starts an installer that runs from the router's memory
#   3. writes OpenWrt into firmware slot 2 (the stock firmware in slot 1 is
#      only read) and checks every byte it wrote
#   4. restarts into OpenWrt and sets up the partition that keeps settings
# Until step 3 nothing on the router changes: switching it off and on
# brings the stock firmware back.
set -o pipefail
cd "$(dirname "$0")"
export TTY=${TTY:-/dev/ttyUSB0}
C="python3 tools/cfe-console.py"
mkdir -p logs; LOG=logs/install-$(date +%Y%m%d-%H%M%S).log
T=out/tftp

say()  { printf '\n\033[1m%s\033[0m\n' "$*"; }
die()  { printf '\nSTOPPED: %s\nThe full console log is in %s\n' "$*" "$LOG" >&2; exit 1; }
ask()  { printf '%s [type yes]: ' "$*"; read -r a; [ "$a" = yes ] || die "not confirmed"; }
seen() { grep -aq "$1" "$LOG"; }

for f in inst.elf first-install slot-install filestruct.bin root.squashfs seqtable.bin; do
	[ -s "$T/$f" ] || die "$T/$f is missing: run ./build.sh first"
done
cp port/initramfs/install-run $T/go.sh && chmod a+r $T/go.sh
[ -r "$TTY" ] && [ -w "$TTY" ] || die "cannot open $TTY. Is the serial adapter plugged in? You may need: sudo usermod -aG dialout \$USER (then log out and in)"
[ -f "${TFTP_PIDFILE:-/run/rtax55-tftpd.pid}" ] || die "the file server is not running. Run: sudo tools/tftp-lab.sh up"

say "Before starting, check the cabling"
echo " - serial adapter wired to the router (GND, RX, TX; NOT the 3.3 V pin)"
echo " - the PC's USB network adapter cabled to the router's blue WAN port"
echo " - nothing else plugged into the router; in particular NOT your home network"
echo "   (the router's bootloader uses 192.168.1.1 and would disturb it)"
ask "Is the cabling as described?"

say "Step 1 of 4: stop the bootloader"
echo "Switch the router OFF now. Then switch it ON (you have 9 minutes)."
$C break "$LOG" ${BREAK_WAIT:-560} || die "the bootloader prompt was not reached. Check the serial wiring (swap RX/TX?) and try again."

say "Step 2 of 4: start the installer from memory (nothing is written yet)"
$C expect "$LOG" 120 "Please press Enter" "r 192.168.1.100:inst.elf" >/dev/null
seen "Please press Enter" || die "the installer did not start. If the log shows 'command status = -18' the router could not reach the PC: check the WAN cable and 'sudo tools/tftp-lab.sh up'. Switch the router off and on to return to stock."
$C log "$LOG" ${SETTLE:-20}		# let the installer finish starting
$C send "$LOG" 4 "" "dmesg -n 1; nft flush ruleset; { ifconfig wan 192.168.1.2 up 2>/dev/null || ifconfig eth0 192.168.1.2 up; }; sleep 3; cd /tmp" >/dev/null || die "the router restarted unexpectedly"

say "Step 3 of 4: write OpenWrt into firmware slot 2"
echo "This replaces whatever is in the router's SECOND firmware slot (normally an"
echo "older copy of the stock firmware). The first slot is not written."
ask "Write OpenWrt to the router now?"
# (the "" keeps the end marker out of the echoed command line)
$C expect "$LOG" 300 "RUN-END" 'tftp -g -r go.sh 192.168.1.100 && sh go.sh; echo RUN-""END' >/dev/null
grep -a -E "^(vendor firmware is at|verified|done:|FIRST-INSTALL|INSTALL-RUN FAILED|could not|missing)" "$LOG" | sed 's/^/   /'
seen "FIRST-INSTALL OK" || die "the installation did not complete. The slot is only marked bootable as the very last step, so the router still starts its stock firmware: switch it off and on."

say "Step 4 of 4: restart into OpenWrt"
$C type "$LOG" "reboot -f"
$C log "$LOG" 150 "Please press Enter" || die "OpenWrt did not reach its console prompt. Look at the end of the log. Switching the router off and on tries again; the serial console still works for a new attempt."
$C log "$LOG" ${SETTLE:-20}
echo "OpenWrt is running from the router's own flash."
echo
echo "OpenWrt keeps its settings in a small partition that the stock firmware"
echo "uses for add-on data (/jffs). It has to be re-formatted once."
ask "Format that partition for OpenWrt's settings?"
$C send "$LOG" 2 "" >/dev/null
$C expect "$LOG" 60 "rootfs_data lebs=" "rtax55-mkdata 4" >/dev/null
seen "rootfs_data lebs=" || die "the settings partition was not set up; OpenWrt works but forgets settings at reboot. Run 'rtax55-mkdata 4' on the router later."
$C type "$LOG" "reboot -f"
$C log "$LOG" 150 "Please press Enter" || echo "(OpenWrt's console prompt was not seen after the restart; give it a minute)"

say "Finished"
cat <<'EOT'
OpenWrt is installed. Next:
  1. sudo tools/tftp-lab.sh down      (gives your network adapter back)
  2. Move the PC's cable to one of the yellow LAN ports.
  3. Open http://192.168.50.1 and log in as "root" (no password yet).
  4. Set a password first, then set up Wi-Fi under Network > Wireless.
  5. Only now connect the blue WAN port to your modem or home network.
INSTALL.md explains upgrading and how to go back to the stock firmware.
EOT
