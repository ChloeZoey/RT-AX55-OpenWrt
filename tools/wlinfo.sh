#!/bin/sh
# Read-only collector for the stock firmware's Wi-Fi state.  Run on the
# router (stock ASUS firmware, over SSH) and save the output on the PC:
#
#   ssh USER@192.168.50.1 'sh -s' < tools/wlinfo.sh > stock/device-info/wlinfo.txt
#
# It changes nothing.  NVRAM is filtered to radio/board variables; names
# that could hold secrets (passwords, keys, SSIDs, PINs, tokens, account
# names) are dropped, but look through the file before sharing it.
echo "### uname";            uname -a
echo "### wl kernel log";    dmesg | grep -i -e 'wl[0-9]' -e 'wl:' -e wlc_ -e hnd -e 'dhd' -e pktfwd -e 'vpci' -e 'pcie' -e 'otp' -e srom | head -200
echo "### interrupts";       grep -i -e wl -e d11 -e m2m -e dhd /proc/interrupts
echo "### modules";          lsmod
echo "### interfaces";       ifconfig -a | grep -e '^[a-z]' -e HWaddr
for i in $(ifconfig -a | awk '/^(wl|eth)[0-9.]+ /{print $1}'); do
	wl -i "$i" ver >/dev/null 2>&1 || continue
	echo "### wl -i $i"
	for c in ver revinfo "cap" status chanspec country "nrate" "phy_tempsense" "txchain" "rxchain" "curpower"; do
		echo "# $c"; wl -i "$i" $c 2>&1 | head -60
	done
done
echo "### nvram (radio and board variables only)"
nvram show 2>/dev/null | grep -E '^(sb/[0-9]+/|[0-9]+:|devpath[0-9]*=|boardtype=|boardrev=|boardnum=|boardflags|sromrev=|xtalfreq=|subvid=|vendid=|NVRAMRev=|wl[0-9]_(hwaddr|country_code|country_rev|chanspec|bw|nband|phytype|corerev|ifname|unit|txchain|rxchain)=|wl_(country_code|unit)=|productid=|odmpid=|territory_code=|HwId=|HwVer=|firmver=|buildno=|extendno=|model=)' \
	| grep -v -i -E 'psk|pass|key|ssid|pin|secret|token|account|user|auth|wps|radius|crypto'
echo "### manufacturing nvram (per-unit radio calibration), if mounted"
ls -l /mnt/nvram 2>/dev/null | head
for f in /mnt/nvram/nvram.nvm /data/.kernel_nvram.setting; do
	[ -r "$f" ] || continue
	echo "# $f"
	tr '\0' '\n' < "$f" | grep -v -i -E 'psk|pass|key|ssid|pin|secret|token|account|user|auth|wps|radius|crypto'
done
echo "### end"
