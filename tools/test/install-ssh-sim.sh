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
OPTS=
while [ $# -gt 0 ]; do
	case "$1" in -O) exit 0;; -o) OPTS="$OPTS $2"; shift 2;; -*) shift;; *) break;; esac
done
T=$1; shift; CMD="$*"; E=$SIMW/e; R=$SIMR
echo "$T: $CMD" >> $SIMW/ssh.log
case "$T" in
root@*)	# a real ssh would ask for a password here (stock firmware still up, or
	# a prompt nobody expects) and would trip over OpenWrt's changing keys
	if [ ! -f $SIMW/finish-mode ]; then
		case "$OPTS" in *BatchMode=yes*) ;; *) touch $SIMW/prompted;; esac
	fi
	case "$OPTS" in *UserKnownHostsFile=/dev/null*) ;; *) touch $SIMW/keys-kept;; esac
	[ -f $SIMW/rebooted ] && [ ! -f $SIMW/no-openwrt ] || exit 255
	# the first two tries after a restart still reach the old system
	n=$(cat $SIMW/tries 2>/dev/null || echo 0); echo $((n+1)) > $SIMW/tries
	[ $n -ge 2 ] || exit 255
	case "$CMD" in
	*openwrt_release*) exit 0;;
	*"on /overlay"*) [ -f $SIMW/has-data ] && exit 0 || exit 1;;
	*reboot*) echo 0 > $SIMW/tries; exit 0;;
	*rtax55-mkdata*) [ -f $SIMW/mkdata-fail ] && echo "ubiformat failed" || echo "ubi1: rootfs_data lebs=96 bad=0 reserved_bad=20";;
	esac; exit 0;;
*)	[ -f $SIMW/rebooted ] && exit 255		# stock is gone after the restart
	[ -f $SIMW/bad-login ] && { echo "Permission denied" >&2; exit 255; }
	case "$CMD" in *reboot*) touch $SIMW/rebooted; exit 0;; esac
	. "$SIMROOT/tools/test/stock-fake-env.sh"; stock_sh "$CMD";;
esac
EOS
# pretend "ip": the PC's route to the router
cat > "$W/bin/ip" <<'EOS'
#!/bin/bash
case "$*" in
*"route get"*)
	if [ -f $SIMW/route-via ]; then echo "192.168.50.1 via 192.168.1.1 dev eth9 src 192.168.1.50 uid 1000"
	elif [ -f $SIMW/no-route ]; then exit 2
	else echo "192.168.50.1 dev eth9 src 192.168.50.23 uid 1000"; fi ;;
*addr*) echo "2: eth9    inet 192.168.50.23/24 brd 192.168.50.255 scope global eth9" ;;
esac
EOS
chmod +x "$W/bin/ssh" "$W/bin/ip"
FAIL=0
run() { # name env-args(ACTIVE SPARE BOOTED) flagfile mode answers rc text
	rm -f $W/rebooted $W/no-openwrt $W/mkdata-fail $W/bad-login $W/ssh.log $W/tries $W/route-via $W/no-route $W/finish-mode $W/has-data
	mkenv $2; for f in $3; do touch $W/$f; done
	[ ! -f $W/finish-mode ] || echo 5 > $W/tries	# OpenWrt has been up for a while
	(cd "$ROOT" && printf '%b' "$5" | PATH="$W/bin:$PATH" LOGIN=admin FILES_DIR="$W/files" WAIT_STEP=0 ./install-ssh.sh $4 > "$W/out.txt" 2>&1); rc=$?
	[ -f $W/prompted ] && { touch $W/prompted-any; rm -f $W/prompted; }
	[ -f $W/keys-kept ] && { touch $W/keys-any; rm -f $W/keys-kept; }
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
run "PC on other network" "8 full First RT-AX55" route-via   ""    ''                1 "not on the router's network"
run "PC has no route"   "8 full First RT-AX55"  no-route     ""    ''                1 "no network route"
run "finish only"       "8 full First RT-AX55"  "rebooted finish-mode" finish 'yes\n' 0 "OpenWrt is installed"
run "finish, already done" "8 full First RT-AX55" "rebooted finish-mode has-data" finish '' 0 "already set up"
run "finish, no OpenWrt" "8 full First RT-AX55" "finish-mode" finish ''               1 "no OpenWrt answers"
[ ! -f $W/prompted-any ] || { echo "FAIL: a login to the fresh OpenWrt could have asked for a password"; FAIL=1; }
[ ! -f $W/keys-any ] || { echo "FAIL: a login to OpenWrt remembered SSH keys"; FAIL=1; }
[ $FAIL = 0 ] && echo "ALL PASS" || exit 1
