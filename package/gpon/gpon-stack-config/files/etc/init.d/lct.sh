#!/bin/sh /etc/rc.common
# Copyright (C) 2009 OpenWrt.org
# Copyright (C) 2011 lantiq.com

. $IPKG_INSTROOT/lib/falcon.sh

START=65

log() {
	logger -s -p daemon.err -t "[onu]" "$*" 2> /dev/console
}

onu() {
	#echo "onu $*"
	result=`/opt/lantiq/bin/onu $*`
	#echo "result $result"
	status=${result%% *}
	if [ "$status" != "errorcode=0" ]; then
		log "onu $* failed: $result"
	fi
}

# ⭐ #CLONE-DELTA(lct mac derive, 2026-09-03): resolve the MAC, and REFUSE rather than program
#    garbage. `onu lan_port_mac_cfg_set` fills the LAN_PORT row-0 `mac_address` field, which is the
#    unicast filter the GPON punt path matches INBOUND frames against — get it wrong and RX is
#    silently zero while TX still works (measured exactly that on the r350 RAM boot: 20 out, 0 in).
# 🔴 THE BUG IS IN THE GUARD, NOT THE LOOKUP. Upstream piped the uci value straight through
#    `sed -e 's/^/0x/'`, so an UNSET macaddr becomes the literal string `0x` — which is NON-EMPTY,
#    so `[ -n "$mac" ]` PASSED and it programmed `0x` as the filter. The guard could not fail.
#    ⇒ validate the RAW colon-form value BEFORE transforming it.
# ⇒ And derive from the U-Boot ethaddr when uci has nothing, via the vendor's own
#    /lib/falcon.sh:falcon_mac_get (sourced at the top of this file). That makes the image
#    unit-agnostic — the config we used to ship hardcoded ONE stick's addresses.
lct_macaddr_resolve() {
	local out
	out=$(uci -q get network.$1.macaddr)
	case "$out" in
		[0-9a-fA-F][0-9a-fA-F]:*:*:*:*:[0-9a-fA-F][0-9a-fA-F]) echo "$out"; return 0 ;;
	esac
	out=$(falcon_mac_get "$2" 2>/dev/null)
	case "$out" in
		[0-9a-fA-F][0-9a-fA-F]:*:*:*:*:[0-9a-fA-F][0-9a-fA-F]) echo "$out"; return 0 ;;
	esac
	return 1
}

lct_mac_cfg_set() {
	local lctname=$(uci -q get network.lct.ifname)
	local port="${lctname##lct}"
	local raw

	[ -n "$port" ] || { log "lct_mac_cfg_set: no network.lct.ifname - LAN_PORT filter NOT set"; return 1; }
	raw=$(lct_macaddr_resolve lct "${lctname:-lct0}") || {
		log "lct_mac_cfg_set: no usable MAC from uci OR falcon_mac_get - LAN_PORT unicast filter NOT programmed, inbound RX WILL BE ZERO"
		return 1
	}
	uci -q set network.lct.macaddr="$raw"
	onu lan_port_mac_cfg_set $port $(echo "$raw" | sed -e 's/^/0x/' -e 's/:/ 0x/g')
}

gpon_lct_setup() {
	# only use ip addr from u-boot if no dm9000 is connected (as on easy98000)
	if [ -e /proc/cpld/ebu ]; then
		case `cat /proc/cpld/ebu` in
		"Ethernet Controller module"*) # dm9000 module
			echo "Found dm9000, don't change config of lct"
			ifup lct
			return 0
			;;
		*)
			echo "No dm9000"
			;;
		esac
	fi

	echo "Setup lct"
	lct_mac_cfg_set

	local ip=$(awk 'BEGIN{RS=" ";FS="="} $1 == "ip" {print $2}' /proc/cmdline)
	local ipaddrenv=$(echo $ip | awk 'BEGIN{FS=":"} {print $1}')
	local gatewayenv=$(echo $ip | awk 'BEGIN{FS=":"} {print $3}')
	local netmaskenv=$(echo $ip | awk 'BEGIN{FS=":"} {print $4}')
	local ipaddr=`echo $ipaddrenv | grep -o -E "^[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}$" | awk -F. '$1<255&&$2<255&&$3<255&&$4<255'`
	local gateway=`echo $gatewayenv | grep -o -E "^[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}$" | awk -F. '$1<255&&$2<255&&$3<255&&$4<255'`
	local netmask=`echo $netmaskenv | grep -o -E "^[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}$" | awk -F. '$1<256&&$2<256&&$3<256&&$4<256'`
	local lct_proto=`uci -q get network.lct.proto`
	[ -n "$ipaddr" ] && uci set network.lct.ipaddr=$ipaddr
	# ⭐ #CLONE-DELTA(lct ip default, 2026-09-03): only apply the vendor DEFAULT when nothing is
	#    configured. Upstream did an unconditional `uci set network.lct.ipaddr="192.168.1.10"`
	#    whenever /proc/cmdline carried no usable `ip=`, which CLOBBERED the address we ship in
	#    /etc/config/network. Measured on the r351 boot: the box came up with .10 PRIMARY and our
	#    192.168.1.1 only as a secondary alias added by the bench tooling — i.e. on a real flash
	#    boot it would have been .10 only, and the "LAN is 192.168.1.1" requirement silently unmet.
	#    ⚠ The log line still fires, and still says "Invaild" (sic, vendor spelling) — keep it, it
	#    is how you tell the cmdline had no ip= at all.
	[ -z "$ipaddr" ] && {
		logger -t "[lct.sh]" "Invaild ip address detected, using default ip address ..."
		[ -n "$(uci -q get network.lct.ipaddr)" ] || uci set network.lct.ipaddr="192.168.1.10"
	}
	[ -n "$gateway" ] && uci set network.lct.gateway=$gateway
	[ -n "$netmask" ] && uci set network.lct.netmask=$netmask
	[ -n "$ipaddr" -o -n "$gateway" -o -n "$netmask" ] && uci commit network
	[ "$lct_proto" != "static" ] && logger -t "[lct.sh]" "Setting Lct Proto back to static ..." uci set network.lct.proto=static && uci commit network
	ifup lct
	[ -n "$lct_vlan" -o -n "$lct_vlan_id" ] && /opt/lantiq/bin/config_onu set_lct_vlan
}

start() {
	echo "==BU:lct-start t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1
	/opt/lantiq/bin/sfp_i2c -c 2>&-
	gpon_lct_setup

	[ -f "/etc/config/.fttdp" ] && {
		# on FttDP8, loop detection needs a valid MAC addr for DSL ports
		# we reuse the LCT specific one
		# same resolve+validate as lct_mac_cfg_set (inert without /etc/config/.fttdp, but leaving
		# the old unguarded form here would be a trap for whoever enables FTTDP)
		local raw
		if raw=$(lct_macaddr_resolve lct lct0); then
			onu lan_port_mac_cfg_set 0 $(echo "$raw" | sed -e 's/^/0x/' -e 's/:/ 0x/g')
		else
			log "fttdp loop-detect MAC unresolved - not programming"
		fi
	}

}
