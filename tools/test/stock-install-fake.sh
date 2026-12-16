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

mkenv() { # ACTIVE_SEQ SPARE(full|empty) BOOTED(First|Second) MODEL
	rm -rf "$W/e"; E=$W/e
	mkdir -p $E/sys/class/ubi $E/sys/class/mtd $E/dev $E/proc $E/tmp/stub $E/tmp/i $E/tmp/state
	cat > $E/proc/mtd <<-EOT
	dev:    size   erasesize  name
	mtd0: 03300000 00020000 "rootfs"
	mtd1: 03300000 00020000 "rootfs_update"
	mtd4: 03300000 00020000 "image"
	mtd5: 03300000 00020000 "image_update"
	mtd9: 00f00000 00020000 "misc2"
	EOT
	mkvols() { # ubi mtd seq
		local u=$1 d=$E/sys/class/ubi/$1 i=0
		mkdir -p $d; echo $2 > $d/mtd_num; echo $LEB > $d/eraseblock_size; echo 407 > $d/total_eraseblocks; echo 1 > $d/bad_peb_count
		for n in rootfs_ubifs METADATACOPY METADATA filestruct_full.bin; do
			mkdir -p $d/../${u}_$i; echo $n > $d/../${u}_$i/name; echo 30 > $d/../${u}_$i/reserved_ebs
			case $n in METADATA*) dd if="$I/seqtable.bin" bs=97 skip=$3 count=1 2>/dev/null > $E/dev/${u}_$i;; *) head -c 1000 /dev/zero > $E/dev/${u}_$i;; esac
			i=$((i+1))
		done
	}
	mkvols ubi0 0 $1
	echo "$2" > $E/tmp/state/spare; echo "$3" > $E/tmp/state/booted; echo "$4" > $E/tmp/state/model
	# stubs
	cat > $E/tmp/stub/nvram <<-'EOT'
	#!/bin/sh
	case "$2" in productid) cat /tmp/state/model;; firmver) echo 3.0.0.4;; buildno) echo 386;; extendno) echo 53370-test;; esac
	EOT
	cat > $E/tmp/stub/bcm_bootstate <<-'EOT'
	#!/bin/sh
	echo "  Boot image state: UNKNOWN (boot latest image)"; echo "  Booted Partition: $(cat /tmp/state/booted)"
	EOT
	cat > $E/tmp/stub/ubiattach <<-'EOT'
	#!/bin/sh
	[ "$1" = -m ] && [ "$2" = 1 ] || exit 1
	[ "$(cat /tmp/state/spare)" = full ] || { echo "ubiattach: error!: cannot attach mtd1" >&2; exit 1; }
	cp -r /tmp/state/ubi3tmpl/sys/* /sys/class/ubi/; cp /tmp/state/ubi3tmpl/dev/* /dev/
	echo attached >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubidetach <<-'EOT'
	#!/bin/sh
	mkdir -p /tmp/state/after; cp /dev/ubi3_* /tmp/state/after/ 2>/dev/null; cp -r /sys/class/ubi/ubi3_* /tmp/state/after/ 2>/dev/null
	rm -rf /sys/class/ubi/ubi3 /sys/class/ubi/ubi3_* /dev/ubi3_*; echo detached >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubirsvol <<-'EOT'
	#!/bin/sh
	# ubirsvol /dev/ubiX -n ID -s BYTES
	echo $(( $5 / 126976 )) > /sys/class/ubi/${1##*/}_$3/reserved_ebs; echo "rsvol $3 $(( $5 / 126976 ))" >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubiupdatevol <<-'EOT'
	#!/bin/sh
	v=${1##*/}; need=$(( ($(wc -c < "$2") + 126975) / 126976 ))
	[ $need -le $(cat /sys/class/ubi/$v/reserved_ebs) ] || { echo "ubiupdatevol: volume too small" >&2; exit 1; }
	cat "$2" > $1; echo "update $(cat /sys/class/ubi/$v/name)" >> /tmp/state/log
	EOT
	echo '#!/bin/sh' > $E/tmp/stub/sync
	chmod +x $E/tmp/stub/*
	# the spare slot as it appears once attached (older stock, sequence 7)
	mkdir -p $E/tmp/state/ubi3tmpl/sys $E/tmp/state/ubi3tmpl/dev
	( E2=$E; E=$E/tmp/state/t; mkdir -p $E/sys/class/ubi $E/dev; mkvols ubi3 1 7
	  cp -r $E/sys/class/ubi/* $E2/tmp/state/ubi3tmpl/sys/; cp $E/dev/* $E2/tmp/state/ubi3tmpl/dev/; rm -rf $E )
	cp "$ROOT/port/initramfs/stock-install" "$ROOT/port/initramfs/slot-install" "$I/filestruct.bin" "$I/root.squashfs" "$I/seqtable.bin" $E/tmp/i/
}
run() { # args for stock-install
	bwrap --ro-bind "$R" / --bind $E/sys /sys --bind $E/dev /dev --bind $E/proc /proc --bind $E/tmp /tmp \
		--dev-bind /dev/null /dev/null --dev-bind /dev/zero /dev/zero --setenv PATH /tmp/stub:/bin:/sbin:/usr/bin:/usr/sbin --chdir /tmp/i \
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
A=$E/tmp/state/after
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
[ "$(dd if=$E/tmp/state/after/ubi3_2 bs=1 skip=58 count=3 2>/dev/null)" = 000 ]; expect "spare slot at 000" 0 $?
[ $FAIL = 0 ] && echo "ALL PASS" || { echo "FAILURES"; exit 1; }
