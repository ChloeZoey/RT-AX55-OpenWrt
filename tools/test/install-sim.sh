#!/bin/bash
# Runs install.sh against a pretend router (tools/test/install-sim.py) and
# checks that every scenario ends the way it should.  No hardware, no
# network; it exercises the installer's sequencing, prompts and messages,
# not the flash writes.  Needs the built files in out/tftp.
#
#   tools/test/install-sim.sh [SCENARIO...]
cd "$(dirname "$0")/../.." || exit 1
W=$(mktemp -d); trap 'kill $SIM 2>/dev/null; rm -rf "$W"' EXIT
: > "$W/pid"; FAIL=0
run() { # scenario answers expected-rc expected-text
	python3 tools/test/install-sim.py "$1" "$W/tty" & SIM=$!
	sleep 1
	printf '%b' "$2" | TTY="$W/tty" TFTP_PIDFILE="$W/pid" BREAK_WAIT=${5:-30} SETTLE=1 ./install.sh > "$W/out.txt" 2>&1; rc=$?
	kill $SIM 2>/dev/null; wait $SIM 2>/dev/null
	if [ "$rc" = "$3" ] && grep -q "$4" "$W/out.txt"; then echo "PASS: $1 (rc $rc, says: $4)"
	else echo "FAIL: $1 (rc $rc, wanted $3 and '$4')"; sed 's/^/    /' "$W/out.txt" | tail -25; FAIL=1; fi
}
want() { [ $# = 0 ] && return 0; for s in "$@"; do [ "$s" = "$S" ] && return 0; done; return 1; }
ALL="$*"
S=ok;           want $ALL && run ok           'yes\nyes\nyes\n' 0 "OpenWrt is installed"
S=fast-reboot;  want $ALL && run fast-reboot  'yes\nyes\nyes\n' 0 "OpenWrt is installed"
S=decline;      want $ALL && run ok           'yes\nno\n'       1 "not confirmed"
S=silent;       want $ALL && run silent       'yes\n'           1 "bootloader prompt was not reached" 8
S=tftp;         want $ALL && run tftp         'yes\n'           1 "installer did not start"
S=install-fail; want $ALL && run install-fail 'yes\nyes\n'      1 "installation did not complete"
S=no-boot;      want $ALL && run no-boot      'yes\nyes\n'      1 "did not reach its console prompt"
S=mkdata-fail;  want $ALL && run mkdata-fail  'yes\nyes\nyes\n' 1 "settings partition was not set up"
[ $FAIL = 0 ] && echo "ALL PASS" || exit 1
