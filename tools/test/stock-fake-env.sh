# Sourced by stock-install-fake.sh and install-ssh-sim.sh: builds a fake
# stock-firmware environment (fake /sys, /dev, /proc/mtd, stub UBI tools)
# under $W/e.  Needs ROOT, I (directory with the built files), W, LEB.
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
	# mtd1 (rootfs_update) is the read-only view, mtd5 (image_update) the writable one
	[ "$1" = -m ] || exit 1
	case "$2" in 1|5) ;; *) exit 1;; esac
	[ -d /sys/class/ubi/ubi3 ] && { echo "ubiattach: error!: already attached" >&2; exit 1; }
	[ "$(cat /tmp/state/spare)" = full ] || { echo "ubiattach: error!: cannot attach mtd$2" >&2; exit 1; }
	if [ -d /tmp/state/after ]; then cp -r /tmp/state/after/sys/* /sys/class/ubi/; cp /tmp/state/after/dev/* /dev/
	else cp -r /tmp/state/ubi3tmpl/sys/* /sys/class/ubi/; cp /tmp/state/ubi3tmpl/dev/* /dev/; fi
	echo $2 > /sys/class/ubi/ubi3/mtd_num
	echo "attached mtd$2" >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubidetach <<-'EOT'
	#!/bin/sh
	[ -d /sys/class/ubi/ubi3 ] || exit 1
	[ "$(cat /sys/class/ubi/ubi3/mtd_num)" = "$2" ] || exit 1
	rm -rf /tmp/state/after; mkdir -p /tmp/state/after/sys /tmp/state/after/dev
	cp /dev/ubi3_* /tmp/state/after/dev/ 2>/dev/null; cp -r /sys/class/ubi/ubi3 /sys/class/ubi/ubi3_* /tmp/state/after/sys/ 2>/dev/null
	rm -rf /sys/class/ubi/ubi3 /sys/class/ubi/ubi3_* /dev/ubi3_*; echo detached >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubirsvol <<-'EOT'
	#!/bin/sh
	# ubirsvol /dev/ubiX -n ID -s BYTES
	[ "$(cat /sys/class/ubi/${1##*/}/mtd_num)" = 5 ] || { echo "ubirsvol: error!: cannot UBI resize volume"; echo "          error 30 (Read-only file system)"; exit 1; } >&2
	echo $(( $5 / 126976 )) > /sys/class/ubi/${1##*/}_$3/reserved_ebs; echo "rsvol $3 $(( $5 / 126976 ))" >> /tmp/state/log
	EOT
	cat > $E/tmp/stub/ubiupdatevol <<-'EOT'
	#!/bin/sh
	[ "$(cat /sys/class/ubi/${1%_*}/mtd_num 2>/dev/null || cat /sys/class/ubi/$(basename ${1%_*})/mtd_num)" = 5 ] || { echo "ubiupdatevol: error 30 (Read-only file system)" >&2; exit 1; }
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
stock_sh() { # run a command line in the fake stock firmware (stdin passed through)
	bwrap --ro-bind "$R" / --bind $E/sys /sys --bind $E/dev /dev --bind $E/proc /proc --bind $E/tmp /tmp \
		--dev-bind /dev/null /dev/null --dev-bind /dev/zero /dev/zero --setenv PATH /tmp/stub:/usr/sbin:/usr/bin:/sbin:/bin --chdir /tmp \
		/bin/sh -c "$1"
}
