#!/bin/sh
. /lib/functions/network.sh

wanup_time=0

while true
do
	network_flush_cache
	ipaddr=`network_get_ipaddr addr wan; echo "$addr"`
	if [ "$ipaddr" == "" ] || [ "$ipaddr" == "0.0.0.0" ]; then
		logger -t "wan_check" "wan ip "
		time=`cat /tmp/wanup_time`
		if [ -z "$time" ] || [ "$time" == "0" ]; then
			/etc/init.d/network restart
			sleep 20
			network_flush_cache
			ipaddr=`network_get_ipaddr addr wan; echo "$addr"`
			if [ "$ipaddr" == "" ] || [ "$ipaddr" == "0.0.0.0" ]; then
				continue
			else
				let wanup_time++
				echo $wanup_time > /tmp/wanup_time
			fi
		else
			ifup wan
			sleep 5
			continue
		fi
	fi
done
