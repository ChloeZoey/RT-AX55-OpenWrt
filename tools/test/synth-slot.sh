# Sourced inside the emulator by the *-qemu.sh tests when no flash backup is
# available: lay out a simulated NAND partition like a firmware slot of the
# stock firmware (same volume names, ids and types as on a real RT-AX55;
# the content is filler).  Needs mkdevs and /t/seqtable.bin.
synth_slot() { # MTDNUM SEQUENCE
	local u d
	ubiformat /dev/mtd$1 -y -q -s 2048 -O 2048 >/dev/null || return 1
	ubiattach -m $1 -O 2048 >/dev/null || return 1
	for d in /sys/class/ubi/ubi[0-9]*; do [ -f $d/mtd_num ] && [ "$(cat $d/mtd_num)" = "$1" ] && u=${d##*/}; done
	mkdevs
	ubimkvol /dev/$u -n 0 -N rootfs_ubifs -S 300 >/dev/null
	ubimkvol /dev/$u -n 1 -N METADATA -S 1 >/dev/null
	ubimkvol /dev/$u -n 2 -N METADATACOPY -S 1 >/dev/null
	ubimkvol /dev/$u -n 10 -N filestruct_full.bin -S 26 -t static >/dev/null
	mkdevs
	dd if=/t/seqtable.bin of=/tmp/synth.rec bs=97 skip=$2 count=1 2>/dev/null
	ubiupdatevol /dev/${u}_1 /tmp/synth.rec; ubiupdatevol /dev/${u}_2 /tmp/synth.rec
	head -c 3000000 /dev/urandom > /tmp/synth.fs; ubiupdatevol /dev/${u}_10 /tmp/synth.fs
	head -c 5000000 /dev/urandom > /tmp/synth.rt; ubiupdatevol /dev/${u}_0 /tmp/synth.rt
	rm -f /tmp/synth.*
	ubidetach -m $1
	echo "synthetic slot on mtd$1 at sequence $2"
}
