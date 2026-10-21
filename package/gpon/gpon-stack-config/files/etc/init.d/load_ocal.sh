#!/bin/sh /etc/rc.common
# Copyright (C) 2007 OpenWrt.org
# Copyright (C) 2011 lantiq.com
START=89
#
# PORTED FROM STOCK 2026-08-10 (#111 overlay unwind / #182 FSM residue).
# Stock ships /etc/init.d/load_ocal.sh at START=89; our overlay had 9 init scripts against
# stock's ~25 and this was one of the missing ones. We SHIP ocal/ocal.real/ocal_pipe in
# /opt/lantiq/bin and have never started it.
#
# ⭐ WHY THIS MATTERS FOR #182: `ocal` is the optical CALIBRATION daemon. Our clone parks in
# OPTIC_STATE_CALIBRATE(8) and re-enters the config sequence (measured state_history
# "8 4 3 2 8 4 3 2 8 4" = TABLE_CALC -> CALIBRATE -> CONFIG -> TABLE_INIT -> ... repeating),
# where stock reaches OPTIC_STATE_RUN(9) and STOPS (its history is "9 8 4 3 2 1 6 0 0 0" with
# three unused slots -> exactly 7 transitions since boot). Confirmed on the spare: `ps` shows
# ocal RUNNING under stock. State 9's only requester is the optic_mode_set ioctl, i.e. USERLAND
# has to ask for RUN, and no process on our clone ever does.
#
# ⚠ THIS IS A HYPOTHESIS UNDER TEST, NOT A KNOWN FIX. It is plausible and cheap; it is not
# proven. The pre-registered falsification is port_scoping/r139_prediction_2026-08-10.txt.
#
# 🔴🔴 ONE ARM OF STOCK'S SCRIPT IS DELIBERATELY OMITTED — BENCH_DEVIATION, reason below.
# Stock's tail does, when `asc0 == 1` and isTod_init is not "true":
#     echo 2  > /sys/class/gpio/export ; echo low > /sys/class/gpio/gpio2/direction
#     echo 32 > /sys/class/gpio/export ; echo low > /sys/class/gpio/gpio32/direction
# MEASURED on this spare 2026-08-10 via `/usr/sbin/fw_printenv`:
#     bertEnable=0 · is1PPS_mode NOT DEFINED · isTod_init NOT DEFINED · asc0=1
# so that arm WOULD execute, and our clone ships a real /usr/sbin/fw_printenv, so it would
# resolve. Driving GPIO 2 and 32 low is stock's ASC0 pad remux — i.e. it is precisely the
# documented mechanism by which STOCK DISABLES ITS OWN SERIAL CONSOLE (project note
# "stock remuxes the ASC0 pads away at probe"). On the bench, serial is the spare's ONLY
# hard-recovery path and a wedge there needs a physical re-seat, which is the one failure this
# project treats as worth pausing for. We already deviate from stock here by keeping serial
# alive, so omitting this arm is consistent with an existing, deliberate deviation.
# ⇒ RE-EVAL TRIGGER: restore this arm only for a FLASHED production image that no longer needs
#   the serial console for recovery (#104). Never for a bench RAM boot.
#
# The bert / 1PPS / TOD arms below are kept faithful. With the env measured above they are all
# inert, but they are cheap and they are what stock does, so a future unit with those variables
# set behaves like stock rather than like a subset of it.

bindir=/opt/lantiq/bin

optic() {
	result=`/opt/lantiq/bin/optic $*`
	status=${result%% *}
	key=`echo $status | cut -d '=' -f 1`
	val=`echo $status | cut -d '=' -f 2`
	if [ "$key" == "errorcode" -a "$val" != "0" ]; then
		echo "optic $* failed: $result"
	fi
}

onu() {
	result=`/opt/lantiq/bin/onu $*`
	status=${result%% *}
	if [ "$status" != "errorcode=0" ]; then
		echo "onu $* failed: $result"
	fi
}

start() {
	local bertEnable
	local isTod_init
	local is1PPS_mode

	echo "==BU:load_ocal-start t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1
	${bindir}/ocal > /dev/console 2> /dev/console &

	bertEnable=`fw_printenv bertEnable 2>&- | cut -f 2 -d '='`
	if [ -n "$bertEnable" ]; then
		if [ "$bertEnable" == "1" ]; then
			sleep 10
			optic bertms 23
			optic berte
		fi
	fi

	is1PPS_mode=`fw_printenv is1PPS_mode 2>&- | cut -f 2 -d '='`
	if [ -n "$is1PPS_mode" ]; then
		if [ "$is1PPS_mode" == "true" ]; then
			onu gpetpcs 2 0 0 0 0
		fi
	fi

	isTod_init=`fw_printenv isTod_init 2>&- | cut -f 2 -d '='`
	if [ -n "$isTod_init" ]; then
		if [ "$isTod_init" == "true" ]; then
			if [ "$is1PPS_mode" == "true" ]; then
				onu gpetpcs 2 3 0 0 0
			else
				onu gpetpcs 0 3 0 0 0
			fi
			# ⚠ stock also does `stty -F /dev/ttyLTQ0 9600` here. OMITTED for the same
			# reason as the asc0 arm: it reconfigures the console UART and would break the
			# bench link. isTod_init is NOT DEFINED on this unit, so this branch is dead
			# today; the omission is recorded so it stays a decision, not an accident.
			sleep 2
			onu gpeti 4095 100 1
		fi
	fi
	# NOTE: stock's `else` arm (the asc0 GPIO-low ASC0 remux) is intentionally absent — see the
	# BENCH_DEVIATION block in this file's header.
}
