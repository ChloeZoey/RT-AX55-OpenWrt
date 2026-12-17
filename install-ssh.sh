#!/bin/bash
# Install OpenWrt on an ASUS RT-AX55 over the network, from its running
# stock firmware.  No serial adapter, no opening the case.
#
# *** EXPERIMENTAL. ***  It has worked once, on one router (2026-12-16),
# whose spare slot had held OpenWrt before.  Other cases have only run in
# simulations (tools/test/stock-install-fake.sh, install-ssh-sim.sh).  If
# OpenWrt does not start afterwards, a serial adapter is the only proven
# way back; reports are welcome.
#
#   ./install-ssh.sh check     only look at the router, change nothing
#   ./install-ssh.sh           install
#   ./install-ssh.sh finish    only the last step (set up the settings
#                              partition), if an installation stopped after
#                              OpenWrt had started
#
# ROUTER=192.168.50.1   the router's address while it runs the stock firmware
# LOGIN=admin           your router login name (asked for if not given)
#
# Before: enable SSH in the ASUS web interface (Administration > System >
# Enable SSH: LAN only), connect the PC to a yellow LAN port, run ./build.sh.
#
# The PC may have one network port (then it is offline during the
# installation) or two (home network on one, the router on the other).  In
# both cases the port that goes to the router needs a 192.168.50.x address,
# which the router hands out by itself.
set -o pipefail
cd "$(dirname "$0")"
ROUTER=${ROUTER:-192.168.50.1}
OWRT_IP=192.168.50.1
T=${FILES_DIR:-out/tftp}
W=$(mktemp -d); trap 'ssh -O exit -o ControlPath="$W/c" x 2>/dev/null; rm -rf "$W"' EXIT
mkdir -p logs; LOG=logs/install-ssh-$(date +%Y%m%d-%H%M%S).log

say()  { printf '\n\033[1m%s\033[0m\n' "$*"; }
die()  { printf '\nSTOPPED: %s\nLog: %s\n' "$*" "$LOG" >&2; exit 1; }
ask()  { printf '%s [type yes]: ' "$*"; read -r a; [ "$a" = yes ] || die "not confirmed"; }

FILES="stock-install slot-install filestruct.bin root.squashfs seqtable.bin"
cp port/initramfs/stock-install port/initramfs/slot-install $T/ 2>/dev/null
for f in $FILES; do [ -s "$T/$f" ] || die "$T/$f is missing: run ./build.sh first"; done
command -v ssh >/dev/null || die "ssh is not installed"

# Is this PC really on the router's LAN?  A PC that is only on the home
# network would send the packets to its home gateway instead.
net_check() {
	command -v ip >/dev/null || return 0
	local r dev src n
	r=$(ip -4 route get "$ROUTER" 2>/dev/null | head -1)
	[ -n "$r" ] || die "this PC has no network route to $ROUTER. Connect it to a yellow LAN port of the router and wait until it has a 192.168.50.x address."
	case "$r" in
	*" via "*) die "this PC is not on the router's network: it would reach $ROUTER through another network ($(echo "$r" | sed 's/ uid.*//')). Connect a network port of the PC to a yellow LAN port of the router and wait until that port has a 192.168.50.x address. If the PC has two ports, the one to the router is the one that needs it." ;;
	esac
	dev=$(echo "$r" | sed -n 's/.* dev \([^ ]*\).*/\1/p'); src=$(echo "$r" | sed -n 's/.* src \([^ ]*\).*/\1/p')
	echo "This PC reaches the router through network port $dev (PC address $src)."
	n=$(ip -4 -o addr show 2>/dev/null | awk '{print $2" "$4}' | grep -c " ${ROUTER%.*}\.")
	[ "$n" -le 1 ] || echo "NOTE: $n network ports of this PC have a ${ROUTER%.*}.x address. If your home network uses the same range as the router, unplug the PC from the home network for the installation."
}
net_hint() {
	command -v ip >/dev/null || return 0
	case "$(ip -4 route get "$OWRT_IP" 2>/dev/null | head -1)" in
	""|*" via "*) echo "Right now this PC has no address on the router's network (192.168.50.x) on the port that goes to the router." ;;
	*) echo "This PC does have an address on the router's network, so the router itself is not answering." ;;
	esac
}

# OpenWrt right after installation: root has no password and its SSH keys
# change between the first two starts, so never ask for a password and do not
# remember keys.  (The stock firmware, still shutting down, would otherwise
# get asked for a "root" password it does not have.)
OQ="ssh -o BatchMode=yes -o UserKnownHostsFile=/dev/null -o StrictHostKeyChecking=no -o LogLevel=ERROR -o ConnectTimeout=5 root@$OWRT_IP"
wait_openwrt() {
	local i
	for i in $(seq 1 60); do
		sleep ${WAIT_STEP:-5}
		$OQ 'grep -q OpenWrt /etc/openwrt_release' 2>/dev/null && { echo; return 0; }
		printf '.'
	done
	echo
	return 1
}
finish() {
	say "Step 4 of 4: set up the partition that keeps OpenWrt's settings"
	echo "OpenWrt keeps its settings where the stock firmware kept add-on data"
	echo "(/jffs). That partition is re-formatted once."
	ask "Format it?"
	$1 'rtax55-mkdata 4' 2>&1 | tee -a "$LOG" | sed 's/^/   /'
	grep -q "rootfs_data lebs=" "$LOG" || die "the settings partition was not set up; OpenWrt works but forgets settings at restart. Run './install-ssh.sh finish', or log in and run 'rtax55-mkdata 4'."
	$1 '(sleep 2; reboot) >/dev/null 2>&1 &'
	echo "Restarting once more (about a minute)"
	sleep ${WAIT_STEP:-5}; sleep ${WAIT_STEP:-5}
	wait_openwrt || die "OpenWrt did not answer after the restart. $(net_hint) Give it a few minutes and open http://$OWRT_IP"

	say "Finished"
	cat <<EOT
OpenWrt is installed. Next:
  1. Open http://$OWRT_IP and log in as "root" (no password yet).
  2. Set a password first, then set up Wi-Fi under Network > Wireless.
  3. Only then connect the blue WAN port to your modem or home network.
INSTALL.md explains upgrading and how to go back to the stock firmware.
EOT
}

net_check

if [ "$1" = finish ]; then
	# OpenWrt may already have a password if you set one; ask for it then
	OI="ssh -o UserKnownHostsFile=/dev/null -o StrictHostKeyChecking=no -o LogLevel=ERROR -o ConnectTimeout=10 root@$OWRT_IP"
	say "Connecting to OpenWrt at $OWRT_IP"
	$OI 'grep -q OpenWrt /etc/openwrt_release' || die "no OpenWrt answers at $OWRT_IP. $(net_hint)"
	$OI 'mount | grep -q "ubi[0-9]*_[0-9]* on /overlay"' && { echo "The settings partition is already set up. Nothing to do."; exit 0; }
	finish "$OI"
	exit 0
fi

[ -n "$LOGIN" ] || { printf 'Router login name (the one for the ASUS web interface): '; read -r LOGIN; }
[ -n "$LOGIN" ] || die "no login name"
# one connection for everything, so the password is asked once; the router's
# key is kept in a throwaway file because it changes when OpenWrt takes over
S="ssh -o ControlMaster=auto -o ControlPath=$W/c -o ControlPersist=300 -o UserKnownHostsFile=$W/kh -o StrictHostKeyChecking=accept-new -o ConnectTimeout=10 $LOGIN@$ROUTER"

say "Connecting to the stock firmware at $ROUTER (it asks for your router password)"
$S true || die "could not log in. Is SSH enabled in the ASUS web interface, and is $ROUTER the router's address?"
$S 'mkdir -p /tmp/owrt && cd /tmp/owrt && cat > stock-install' < $T/stock-install || die "upload failed"
$S 'cat > /tmp/owrt/slot-install' < $T/slot-install || die "upload failed"

say "Checking the router (nothing is changed)"
$S '/bin/sh /tmp/owrt/stock-install check' 2>&1 | tee -a "$LOG" | sed 's/^/   /'
grep -q "STOCK-CHECK OK" "$LOG" || die "this router cannot be installed this way right now; the reason is above."
[ "$1" = check ] && { echo; echo "Check passed. Run ./install-ssh.sh to install."; exit 0; }

say "Step 1 of 4: copy the files to the router's memory"
for f in filestruct.bin root.squashfs seqtable.bin; do
	printf '   %s ... ' $f
	$S "cat > /tmp/owrt/$f" < $T/$f || die "upload of $f failed"
	a=$(md5sum < $T/$f | cut -c1-32); b=$($S "md5sum < /tmp/owrt/$f" | cut -c1-32)
	[ "$a" = "$b" ] || die "$f arrived damaged"
	echo ok
done

say "Step 2 of 4: write OpenWrt into the router's spare firmware slot"
echo "The spare slot normally holds the previous stock firmware version. The"
echo "slot the router is running from is not written."
echo "From here on you need a way back if OpenWrt does not start: this path"
echo "has only worked on one router so far. Without a serial adapter the only"
echo "way back is ASUS's rescue mode (INSTALL.md, 'If something goes wrong'),"
echo "which is untried with this port."
ask "Write OpenWrt to the router now?"
$S 'cd /tmp/owrt && /bin/sh ./stock-install install filestruct.bin root.squashfs seqtable.bin' 2>&1 | tee -a "$LOG" | sed 's/^/   /'
grep -q "STOCK-INSTALL OK" "$LOG" || die "the installation did not complete. The spare slot is only marked bootable as the very last step, so the router keeps starting its stock firmware."

say "Step 3 of 4: restart into OpenWrt"
echo "Unplug the cable from the blue WAN port now if one is connected."
ask "Restart the router?"
$S 'sync; (sleep 2; reboot) >/dev/null 2>&1 &' ; ssh -O exit -o ControlPath="$W/c" x 2>/dev/null
echo "Waiting for OpenWrt (up to five minutes; the PC gets a new address from it on the way)"
# give the stock firmware time to go down before the first try
sleep ${WAIT_STEP:-5}; sleep ${WAIT_STEP:-5}
wait_openwrt || die "OpenWrt did not answer at $OWRT_IP. $(net_hint) If the router shows only the power light after several minutes, switch it off and on; if the stock firmware does not come back by itself, the serial console (INSTALL.md) is the way in. If OpenWrt does answer later, run './install-ssh.sh finish'."
echo "OpenWrt is running."

finish "$OQ"
