#!/bin/sh /etc/rc.common
# Copyright (C) 2011 OpenWrt.org
# Copyright (C) 2011 lantiq.com
# Clone deltas vs stock (S19c, 2026-07-28):
#  - LD_LIBRARY_PATH wrapper (clone has no /opt/lantiq/lib in ld.so search path)
#  - ubus.sock compat symlink: stock omcid's LCT path connects to /var/run/ubus.sock;
#    modern OpenWrt puts the socket at /var/run/ubus/ubus.sock (NULL-deref segfault
#    in omcid without this)
START=81

USOCK_BIN=/opt/lantiq/bin/omci_usock_server

start() {
	[ -S /var/run/ubus/ubus.sock ] && [ ! -e /var/run/ubus.sock ] && \
		ln -s /var/run/ubus/ubus.sock /var/run/ubus.sock
	env LD_LIBRARY_PATH=/opt/lantiq/lib ${USOCK_BIN} > /dev/console 2> /dev/console &
	while true; do
		[ -e /tmp/omci_usock ] && break
	done
}

stop() {
	killall ${USOCK_BIN}
}
