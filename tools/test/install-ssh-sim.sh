#!/bin/bash
# Runs install-ssh.sh with a pretend "ssh" in front of it.  Logins to the
# stock firmware run in the fake stock environment of stock-fake-env.sh
# (the stock firmware's own shell, stub UBI tools); logins to OpenWrt are
# answered by a few canned replies.  Checks the installer's sequencing,
# uploads, prompts and messages - not real flash writes or a real network.
#
#   tools/test/install-ssh-sim.sh
#
# Needs the same developer setup as stock-install-fake.sh.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
R=$ROOT/stock/rootfs; I=$ROOT/out/install; LEB=126976
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
[ -x "$R/bin/busybox" ] || { echo "no stock root filesystem in $R"; exit 1; }
. "$ROOT/tools/test/stock-fake-env.sh"
mkdir -p "$W/bin" "$W/files"
cp "$I/filestruct.bin" "$I/root.squashfs" "$I/seqtable.bin" "$W/files/"
export SIMW=$W SIMROOT=$ROOT SIMR=$R
cat > "$W/bin/ssh" <<'EOS'
#!/bin/bash
# pretend ssh: [options] user@host [command]
while [ $# -gt 0 ]; do
	case "$1" in -O) exit 0;; -o) shift 2;; -*) shift;; *) break;; esac
done
T=$1; shift; CMD="$*"; E=$SIMW/e; R=$SIMR
echo "$T: $CMD" >> $SIMW/ssh.log
case "$T" in
root@*)	[ -f $SIMW/rebooted ] && [ ! -f $SIMW/no-openwrt ] || exit 255
	case "$CMD" in
	*openwrt_release*) exit 0;;
	*rtax55-mkdata*) [ -f $SIMW/mkdata-fail ] && echo "ubiformat failed" || echo "ubi1: rootfs_data lebs=96 bad=0 reserved_bad=20";;
	esac; exit 0;;
*)	[ -f $SIMW/rebooted ] && exit 255		# stock is gone after the restart
	[ -f $SIMW/bad-login ] && { echo "Permission denied" >&2; exit 255; }
	case "$CMD" in *reboot*) touch $SIMW/rebooted; exit 0;; esac
	. "$SIMROOT/tools/test/stock-fake-env.sh"; stock_sh "$CMD";;
esac
EOS
chmod +x "$W/bin/ssh"
FAIL=0
run() { # name env-args(ACTIVE SPARE BOOTED) flagfile mode answers rc text
	rm -f $W/rebooted $W/no-openwrt $W/mkdata-fail $W/bad-login $W/ssh.log
	mkenv $2; [ -z "$3" ] || touch $W/$3
	(cd "$ROOT" && printf '%b' "$5" | PATH="$W/bin:$PATH" LOGIN=admin FILES_DIR="$W/files" WAIT_STEP=0 ./install-ssh.sh $4 > "$W/out.txt" 2>&1); rc=$?
	if [ "$rc" = "$6" ] && grep -q "$7" "$W/out.txt"; then echo "PASS: $1 (rc $rc, says: $7)"
	else echo "FAIL: $1 (rc $rc, wanted $6 and '$7')"; sed 's/^/    /' "$W/out.txt" | tail -25; FAIL=1; fi
}
wrote() { grep -q -E "update|rsvol" $E/tmp/state/log 2>/dev/null; }
run "check only"        "8 full First RT-AX55"  ""           check ''                0 "Check passed"
wrote && { echo "FAIL: check wrote something"; FAIL=1; }
run "install"           "8 full First RT-AX55"  ""           ""    'yes\nyes\nyes\n' 0 "OpenWrt is installed"
[ "$(dd if=$E/tmp/state/after/dev/ubi3_2 bs=1 skip=58 count=3 2>/dev/null)" = 009 ] && cmp -s $E/tmp/state/after/dev/ubi3_0 "$I/root.squashfs" || { echo "FAIL: spare slot content after install"; FAIL=1; }
run "decline the write" "8 full First RT-AX55"  ""           ""    'no\n'            1 "not confirmed"
wrote && { echo "FAIL: declined run wrote something"; FAIL=1; }
run "stock in 2nd slot" "8 full Second RT-AX55" ""           ""    'yes\n'           1 "cannot be installed this way"
run "wrong password"    "8 full First RT-AX55"  bad-login    ""    ''                1 "could not log in"
run "OpenWrt never up"  "8 full First RT-AX55"  no-openwrt   ""    'yes\nyes\n'      1 "did not answer"
run "settings fail"     "8 full First RT-AX55"  mkdata-fail  ""    'yes\nyes\nyes\n' 1 "settings partition was not set up"
[ $FAIL = 0 ] && echo "ALL PASS" || exit 1
