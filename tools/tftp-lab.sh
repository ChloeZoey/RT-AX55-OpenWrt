#!/bin/bash
# TFTP server for the bootloader (CFE) session, isolated in a network
# namespace so its 192.168.1.x addresses cannot collide with the home LAN.
#
#   sudo tools/tftp-lab.sh up      move the USB adapter into namespace "cfe",
#                                  give it 192.168.1.100/24, serve the images
#   sudo tools/tftp-lab.sh ping    ping the router (192.168.1.1) from inside
#   sudo tools/tftp-lab.sh log     show what the router has requested
#   sudo tools/tftp-lab.sh down    stop, and hand the adapter back
#
# Nothing here touches the router.  While "up", the adapter is invisible to
# NetworkManager and the stock firmware's 192.168.50.1 is unreachable.
set -e
# the USB Ethernet adapter; its name depends on the USB port it is in
IF=${IF:-$(ls /sys/class/net | grep -E "^en.*u[0-9]+(c[0-9]+)?$" | head -1)}
[ -n "$IF" ] || IF=$(ip netns exec cfe ls /sys/class/net 2>/dev/null | grep -E "^en.*u[0-9]+(c[0-9]+)?$" | head -1)
NS=cfe
HOST_IP=${HOST_IP:-192.168.1.100}
HERE0=$(cd "$(dirname "$0")/.." && pwd)
# served straight from the project, so new images need no sudo
ROOT="$HERE0/out/tftp"
LOG=/run/rtax55-tftpd.log
PIDF=/run/rtax55-tftpd.pid
HERE=$(cd "$(dirname "$0")/.." && pwd)

[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }

case "$1" in
up)
	[ -d "$ROOT" ] || { echo "run tools/mk_tftp_dir.sh first"; exit 1; }
	[ -f "$PIDF" ] && kill "$(cat $PIDF)" 2>/dev/null || true; sleep 1
	ip netns add $NS 2>/dev/null || true
	ip link set "$IF" netns $NS 2>/dev/null || true   # may already be inside
	ip -n $NS link set lo up
	ip -n $NS addr replace $HOST_IP/24 dev "$IF"
	ip -n $NS link set "$IF" up
	: > "$LOG"
	ip netns exec $NS /usr/sbin/in.tftpd -L -vvv -u root -a $HOST_IP:69 -s "$ROOT" >>"$LOG" 2>&1 &
	echo $! > "$PIDF"
	sleep 1
	kill -0 "$(cat $PIDF)" || { echo "tftpd failed to start:"; cat "$LOG"; exit 1; }
	echo "serving $ROOT on $HOST_IP ($IF, namespace $NS):"
	ls -l "$ROOT"
	;;
ping)
	ip netns exec $NS ping -c 3 ${2:-192.168.1.1}
	;;
diag)
	# link state, reachability of the bootloader, then 40 s of traffic
	ip -n $NS -br link show "$IF"; ip -n $NS -br addr show "$IF"
	ip netns exec $NS ping -c 3 -W 1 192.168.1.1 || true
	ip -n $NS neigh
	echo "capturing 40 s ..."
	ip netns exec $NS timeout 40 tcpdump -n -e -i "$IF" -c 60 2>&1 | tee /run/rtax55-diag.txt | tail -40
	chmod a+r /run/rtax55-diag.txt
	;;
lan)
	# reach OpenWrt's own LAN address from inside the namespace and test
	# ping, web and SSH; result readable in /run/rtax55-lan.txt
	R=${2:-192.168.50.1}; O=/run/rtax55-lan.txt
	ip -n $NS addr replace ${R%.*}.100/24 dev "$IF"
	{
	echo "== ping";  ip netns exec $NS ping -c 3 -W 1 $R | tail -2
	echo "== http";  ip netns exec $NS curl -s -m 5 -o /dev/null -w "code=%{http_code} bytes=%{size_download}\n" -L http://$R/
	echo "== ssh";   ip netns exec $NS ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@$R 'echo SSH_OK; uname -r; cat /proc/loadavg'
	} > $O 2>&1 || true
	chmod a+r $O; sed 's/..:..:..:..:..:../MAC/g' $O
	;;
log)
	cat "$LOG" 2>/dev/null
	journalctl -t in.tftpd --since "-2h" --no-pager 2>/dev/null | tail -30
	;;
down)
	[ -f "$PIDF" ] && kill "$(cat $PIDF)" 2>/dev/null || true
	rm -f "$PIDF"
	ip netns del $NS 2>/dev/null || true   # the adapter returns to the host
	echo "namespace removed; NetworkManager will pick $IF up again"
	;;
*)
	sed -n '2,12p' "$0"; exit 1 ;;
esac
