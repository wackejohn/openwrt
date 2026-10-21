#!/bin/sh /etc/rc.common
# Copyright (C) 2010 OpenWrt.org
# Copyright (C) 2011 lantiq.com
START=45

recover_stamp=/etc/optic/.goi_recovered

goi_config_recover() {
	TAR_FILE='/tmp/goi.tar.gz'
	ENV_VARIABLE='goi_config'

	local goi_config
	goi_config=`fw_printenv ${ENV_VARIABLE} 2>&-` || return 1

	# base64 decode (busybox uudecode not built): strip the uuencode
	# "begin-base64 644 ..." header (line 1) + "====" footer, then base64 -d.
	echo ${goi_config} | sed "s/^${ENV_VARIABLE}=//" | tr '@' '\n' | sed -e '1d' -e '/^====$/d' | base64 -d > ${TAR_FILE} && \
	tar zxf ${TAR_FILE} -C / && \
	rm -f ${TAR_FILE}
}

start () {
	if [ -e /etc/fw_env.config ]; then
		if [ ! -e ${recover_stamp} ]; then
			logger -t "[recover_goi]" "Recovering goi_config from U-Boot."
			goi_config_recover && touch ${recover_stamp}
		fi
	fi
}
