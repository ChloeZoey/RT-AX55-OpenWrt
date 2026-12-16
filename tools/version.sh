#!/bin/sh
# Print this port's own version: the number from the VERSION file and the
# git commit the build was made from.
#
#   tools/version.sh           0.1.0 (1a2b3c4d)
#   tools/version.sh release   the lines of /etc/rtax55-release
#   tools/version.sh epoch     time of that commit (now, if files differ from it)
#
# "-dirty" after the commit means files differed from that commit;
# "unknown" means the source was not a git checkout.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VER=$(tr -d ' \n' < "$ROOT/VERSION" 2>/dev/null); [ -n "$VER" ] || VER=unknown
COMMIT=$(git -C "$ROOT" rev-parse --short=8 HEAD 2>/dev/null) || COMMIT=unknown
if [ "$COMMIT" != unknown ] && [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ]; then
	COMMIT="$COMMIT-dirty"
fi
# the GitHub address of the checkout, for the router's update reminder
REPO=$(git -C "$ROOT" remote get-url origin 2>/dev/null)
case "$REPO" in
git@github.com:*)       REPO="https://github.com/${REPO#git@github.com:}" ;;
ssh://git@github.com/*) REPO="https://github.com/${REPO#ssh://git@github.com/}" ;;
https://github.com/*)   ;;
*)                      REPO= ;;
esac
REPO=${REPO%.git}
case "$1" in
release)
	echo "RTAX55_VERSION=\"$VER\""
	echo "RTAX55_COMMIT=\"$COMMIT\""
	echo "RTAX55_BUILD_DATE=\"$(date -u +%Y-%m-%d)\""
	echo "RTAX55_REPO=\"$REPO\""
	;;
epoch)
	case "$COMMIT" in
	unknown|*-dirty) date +%s ;;
	*) git -C "$ROOT" log -1 --format=%ct ;;
	esac ;;
*)	echo "$VER ($COMMIT)" ;;
esac
