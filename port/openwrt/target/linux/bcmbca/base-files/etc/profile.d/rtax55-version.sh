# show this port's own version at login, under OpenWrt's banner
if [ -r /etc/rtax55-release ]; then
	. /etc/rtax55-release
	echo " RT-AX55 port $RTAX55_VERSION (commit $RTAX55_COMMIT, built $RTAX55_BUILD_DATE)"
	echo
	unset RTAX55_VERSION RTAX55_COMMIT RTAX55_BUILD_DATE
fi
