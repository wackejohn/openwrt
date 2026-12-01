#!/bin/sh
#usbport=`dmesg | grep qcserial | grep "1.0" | sed "s/\[[^]]\+\]//g" | sed 's/^[ \t]*//g' | cut -d ' ' -f 2 | cut -d '-' -f 1`
#usbport=`ls /sys/devices/platform/fe380000.usb | grep usb | grep -v phy | sed 's/\(.*\)\(.\)$/\2'/`
#actual_dev="/sys/devices/platform/fe380000.usb/usb$usbport/$usbport-1"
conf_dev=`uci -q get network.wan.device`
if [ -n "$usbport" ] && [ -n "`echo $conf_dev | grep 'usb'`" ] && [ "$actual_dev" != "$conf_dev" ]; then
	logger -t "modem_path" "modem path changed, updating to network config ..."
	uci -q set network.wan.device="$actual_dev"
	uci commit
fi
