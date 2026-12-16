#!/bin/bash
# Dry run of port/initramfs/stock-install + slot-install under the STOCK
# firmware's own shell (BusyBox, run through qemu-user inside bubblewrap),
# against a fake /sys, /dev and /proc/mtd.  The UBI tools and nvram are
# stubs that work on plain files, so this checks the scripts' logic and
# their compatibility with the stock shell - not the flash writes.
#
#   tools/test/stock-install-fake.sh
#
# Needs a complete unpacked stock root filesystem in stock/rootfs (developer
# setup; tools/import-stock.sh does not provide one), bwrap, qemu-arm-static
# registered with binfmt_misc, and the built files in out/install.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
R=$ROOT/stock/rootfs; I=$ROOT/out/install
W=${WORK:-$(mktemp -d)}
[ -x "$R/bin/busybox" ] || { echo "no stock root filesystem in $R"; exit 1; }
LEB=126976

. "$ROOT/tools/test/stock-fake-env.sh"
run() { # args for stock-install
	bwrap --ro-bind "$R" / --bind $E/sys /sys --bind $E/dev /dev --bind $E/proc /proc --bind $E/tmp /tmp \
		--dev-bind /dev/null /dev/null --dev-bind /dev/zero /dev/zero --setenv PATH /tmp/stub:/usr/sbin:/usr/bin:/sbin:/bin --chdir /tmp/i \
		/bin/sh /tmp/i/stock-install "$@" 2>&1 | tee "$W/last.out" | sed 's/^/    /'
	return ${PIPESTATUS[0]}
}
FAIL=0
expect() { # description wanted-rc actual-rc
	if [ "$2" = "$3" ]; then echo "  PASS: $1"; else echo "  FAIL: $1 (rc $3, wanted $2)"; FAIL=1; fi
}
echo "== 1. check, normal router (stock in first slot at 008)"
mkenv 8 full First RT-AX55; rc=0; run check || rc=$?; expect "check passes" 0 $rc
[ ! -d $E/tmp/state/after ] || ! grep -q update $E/tmp/state/log; expect "check wrote nothing" 0 $?
echo "== 2. install on the same"
rc=0; run install filestruct.bin root.squashfs seqtable.bin || rc=$?; expect "install passes" 0 $rc
A=$E/tmp/state/after/dev
[ "$(dd if=$A/ubi3_2 bs=1 skip=58 count=3 2>/dev/null)" = 009 ] && cmp -s $A/ubi3_1 $A/ubi3_2; expect "spare slot is at 009 in both records" 0 $?
cmp -s $A/ubi3_3 "$I/filestruct.bin" && cmp -s $A/ubi3_0 "$I/root.squashfs"; expect "boot files and root filesystem written" 0 $?
[ "$(dd if=$E/dev/ubi0_2 bs=1 skip=58 count=3 2>/dev/null)" = 008 ]; expect "running slot still 008" 0 $?
echo "    order: $(tr '\n' ',' < $E/tmp/state/log)"
echo "== 3. stock runs from the second slot"
mkenv 8 full Second RT-AX55; rc=0; run install filestruct.bin root.squashfs seqtable.bin || rc=$?; expect "refused" 1 $rc; grep -q "^REFUSED" "$W/last.out"; expect "with a reason" 0 $?
! grep -q -E "update|rsvol" $E/tmp/state/log 2>/dev/null; expect "nothing written" 0 $?
echo "== 4. spare slot empty"
mkenv 8 empty First RT-AX55; rc=0; run install filestruct.bin root.squashfs seqtable.bin || rc=$?; expect "refused" 1 $rc; grep -q "^REFUSED" "$W/last.out"; expect "with a reason" 0 $?
echo "== 5. other model"
mkenv 8 full First RT-AX56U; rc=0; run install filestruct.bin root.squashfs seqtable.bin || rc=$?; expect "refused" 1 $rc; grep -q "^REFUSED" "$W/last.out"; expect "with a reason" 0 $?
echo "== 6. running slot at 999 (wrap)"
mkenv 999 full First RT-AX55; rc=0; run install filestruct.bin root.squashfs seqtable.bin || rc=$?; expect "install passes" 0 $rc
[ "$(dd if=$E/tmp/state/after/dev/ubi3_2 bs=1 skip=58 count=3 2>/dev/null)" = 000 ]; expect "spare slot at 000" 0 $?
[ $FAIL = 0 ] && echo "ALL PASS" || { echo "FAILURES"; exit 1; }
