#!/bin/bash
# How far is this revision behind?  Read-only; needs network access.
# Contacts github.com (OpenWrt), git.openwrt.org and kernel.org.
#
#   tools/check-updates.sh
#
# Prints the age of the OpenWrt versions pinned in build.sh, what OpenWrt's
# development branch has done since (kernel bumps, entries that look like
# security fixes), the newest kernel of the pinned series, and whether
# OpenWrt has a newer stable branch.  See docs/updating.md.
set -o pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
eval "$(grep -E '^(OPENWRT_COMMIT|FEED_PACKAGES|FEED_LUCI)=' "$ROOT/build.sh")"
C=${XDG_CACHE_HOME:-$HOME/.cache}/rt-ax55-openwrt-history.git
URL=https://github.com/openwrt/openwrt.git

# a history-only copy (no file contents) is enough and stays small
if [ ! -d "$C" ]; then
	echo "fetching OpenWrt's history (once, about a minute) ..."
	git clone -q --bare --filter=blob:none --single-branch --branch main "$URL" "$C" || { echo "cannot reach $URL"; exit 1; }
else
	git -C "$C" fetch -q origin main:main || { echo "cannot reach $URL"; exit 1; }
fi
git -C "$C" cat-file -e "$OPENWRT_COMMIT" 2>/dev/null || { echo "the pinned commit is not on OpenWrt's main branch"; exit 1; }
kver() { git -C "$C" show "$1:target/linux/generic/kernel-$2" 2>/dev/null | sed -n 's/^LINUX_VERSION-.* = //p'; }
SER=$(sed -n 's/^KERNEL_PATCHVER:=//p' "$ROOT/port/openwrt/target/linux/bcmbca/Makefile")
PD=$(git -C "$C" log -1 --format=%cs "$OPENWRT_COMMIT")
N=$(git -C "$C" rev-list --count "$OPENWRT_COMMIT..main")
echo "pinned OpenWrt:   ${OPENWRT_COMMIT:0:12} of $PD ($(( ( $(date +%s) - $(git -C "$C" log -1 --format=%ct "$OPENWRT_COMMIT") ) / 86400 )) days old), kernel $SER$(kver "$OPENWRT_COMMIT" "$SER")"
echo "OpenWrt main now: $(git -C "$C" log -1 --format='%h of %cs' main), $N commits ahead"
if git -C "$C" cat-file -e "main:target/linux/generic/kernel-$SER" 2>/dev/null; then
	echo "  kernel on main: $SER$(kver main "$SER")"
else
	echo "  kernel on main: series $SER is GONE from main - see docs/updating.md, 'next kernel series'"
fi
for r in $(git ls-remote --heads "$URL" 'openwrt-*' 2>/dev/null | sed 's|.*refs/heads/||' | sort -V | tail -1); do
	echo "  newest stable branch: $r"
done
K=$(wget -q -T 20 -O - https://www.kernel.org/releases.json | python3 -c "
import json,sys
for r in json.load(sys.stdin)['releases']:
    if r['version'].startswith('$SER.'): print(r['version'], '(released', r['released']['isodate'] + (', END OF LIFE' if r['iseol'] else '') + ')')
" 2>/dev/null)
echo "kernel.org:       ${K:-series $SER not listed (end of life?)}"
for f in "packages $FEED_PACKAGES https://git.openwrt.org/feed/packages.git" "luci $FEED_LUCI https://git.openwrt.org/project/luci.git"; do
	set -- $f; h=$(git ls-remote "$3" refs/heads/master 2>/dev/null | cut -c1-40)
	[ "$h" = "$2" ] && echo "feed $1: current" || echo "feed $1: pinned ${2:0:12}, now ${h:0:12}"
done
if [ "$N" -gt 0 ]; then
	echo
	echo "Since the pin, on main (kernel bumps and entries mentioning CVE/security):"
	git -C "$C" log --format='  %cs %s' "$OPENWRT_COMMIT..main" | grep -i -E 'kernel: bump|CVE|security|vuln' | head -30
fi
echo
echo "Not checked here: new ASUS firmware (vendor Wi-Fi driver) - look at ASUS's RT-AX55 download page."
