#!/bin/sh /etc/rc.common
# Copyright (C) 2009 OpenWrt.org
# Copyright (C) 2010 lantiq.com
START=61

. $IPKG_INSTROOT/lib/falcon.sh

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

ploam_config() {
	local nSerial
	nSerial=""
	for i in `seq 5`; 
	do
		nSerial=`/opt/lantiq/bin/sfp_i2c -g 2>&- | cut -f 2 -d '='`
		if [ -n "$nSerial" ]; then
		break
		fi
	done
	if [ -z "$nSerial" ]; then
		nSerial=`fw_printenv nSerial 2>&- | cut -f 2 -d '='`
		if [ -z "$nSerial" ]; then
			# create out of lantiq OID and ether mac the serial number
			ethaddr=$(awk 'BEGIN{RS=" ";FS="="} $1 == "ethaddr" {print $2}' /proc/cmdline)
			nSerial=$(echo $ethaddr | awk 'BEGIN{FS=":"} {print "SPTC"$3""$4""$5""$6""}')
		fi
	fi
	onu ploam_init
	logger -t "[onu]" "Using ploam serial number: $nSerial"
	onu gtcsns $nSerial
}

# bool bDlosEnable
# bool bDlosInversion
# uint8_t nDlosWindowSize
# uint32_t nDlosTriggerThreshold
# uint8_t nLaserGap
# uint8_t nLaserOffset
# uint8_t nLaserEnEndExt
# uint8_t nLaserEnStartExt
#
# GTC_powerSavingMode_t ePower
#    GPON_POWER_SAVING_MODE_OFF = 0
#    GPON_POWER_SAVING_DOZE = 1,
#    GPON_POWER_SAVING_CYCLIC_SLEEP = 2,
#    GPON_POWER_SAVING_WATCHFUL_SLEEP = 4,

gtc_config() {
	local bDlosEnable
	local bDlosInversion
	local nDlosWindowSize
	local nDlosTriggerThreshold
	local ePower
	local nLaserGap
	local nLaserOffset
	local nLaserEnEndExt
	local nLaserEnStartExt
	local nPassword
	local nT01
	local nT02

	local nDyingGaspEnable
	local nDyingGaspHyst
	local nDyingGaspMsg

	config_get bDlosEnable "gtc" bDlosEnable
	config_get bDlosInversion "gtc" bDlosInversion
	config_get nDlosWindowSize "gtc" nDlosWindowSize
	config_get nDlosTriggerThreshold "gtc" nDlosTriggerThreshold
	config_get ePower "gtc" ePower
	config_get nLaserGap "gtc" nLaserGap
	config_get nLaserOffset "gtc" nLaserOffset
	config_get nLaserEnEndExt "gtc" nLaserEnEndExt
	config_get nLaserEnStartExt "gtc" nLaserEnStartExt
	nPassword=""
	nPassword=`fw_printenv nPassword 2>&- | cut -f 2 -d '='`
	if [ -z "$nPassword" ]; then
		config_get nPassword "ploam" nPassword
	fi
	config_get nRogueMsgIdUpstreamReset "ploam" nRogueMsgIdUpstreamReset
	config_get nRogueMsgRepeatUpstreamReset "ploam" nRogueMsgRepeatUpstreamReset
	config_get nRogueMsgIdDeviceReset "ploam" nRogueMsgIdDeviceReset
	config_get nRogueMsgRepeatDeviceReset "ploam" nRogueMsgRepeatDeviceReset
	config_get nRogueEnable "ploam" nRogueEnable
	config_get nT01 "ploam" nT01
	config_get nT02 "ploam" nT02
	config_get nDyingGaspHyst "gtc" nDyingGaspHyst
	config_get nDyingGaspMsg "gtc" nDyingGaspMsg

	onu gtccs 3600000 5 9 10 $nRogueMsgIdUpstreamReset $nRogueMsgRepeatUpstreamReset $nRogueMsgIdDeviceReset $nRogueMsgRepeatDeviceReset $nRogueEnable $nT01 $nT02 $(falcon_ploam_emergency_stop_state_get) $nPassword
	onu gtci $bDlosEnable $bDlosInversion $nDlosWindowSize $nDlosTriggerThreshold $nLaserGap $nLaserOffset $nLaserEnEndExt $nLaserEnStartExt

	fw_setenv nDyingGaspEnable 0

	# ⛔ #FINDING(2026-09-03): THIS LINE ALWAYS FAILS WITH errorcode=-4, AND IT IS STOCK'S OWN
	#    BUG, REPRODUCED FAITHFULLY. Do not "fix" it without reading this.
	#    · -4 is ONU_STATUS_GPE_NOT_INITIALIZED (drv_onu_error.h:37), not a usage error.
	#    · `onu gpei` (GPE init) is called MUCH LATER in this same script, so psmcs runs before
	#      the GPE exists. **STOCK'S onu.sh HAS THE IDENTICAL ORDERING** — psmcs at line 107,
	#      gpei at line 151 (ours is at 172 only because of the comments we added). Verified by
	#      diffing against `device_backup/gpon_stack.tar.gz`'s own copy.
	#    · CONSEQUENCE: the PSM power-save configuration is never applied. Invisible on a
	#      fiber-less bench; it is a PON feature, so it matters only once we are on fiber.
	#    🔴 AND THE PREVIOUSLY RECORDED EXPLANATION WAS WRONG — corrected here. CLAUDE.md said
	#      `config_get ePower "gtc" ePower` reads the wrong section so ePower expands EMPTY and
	#      the CLI gets NINE arguments and prints its usage. Measured: `config gpon 'gtc'` IS a
	#      real section (etc/config/gpon:12), ePower resolves to 0, the log line shows TEN
	#      values, and the oracle's own psmcs usage text lists exactly TEN input parameters. The
	#      argument count is CORRECT; the handler genuinely rejects the call.
	#    ⚠ THE LOG LINE IS NOT A dmesg LINE. It is this script's stdout on the serial console —
	#      `psmcs` appears 0 times in the clone's `dmesg` and once in the serial boot log. Note
	#      the prefix: the CLI writes `[onu]:` (colon), the driver writes `[onu] ` (space).
	#    ⇒ FIX ONLY WITH THE FIBER MILESTONE: moving psmcs after gpei is a deliberate divergence
	#      from stock's script and changes when PSM is configured. Decide it then, not now.
	onu psmcs $ePower 0 0 0 0 0 0 0 0 0
}

nmea_config() {
	local nmea_format
	local time_offset

	config_load nmea
	config_get nmea_format "message" nmea_format
	config_get time_offset "message" time_offset
	onu gpe_tod_nmea_cfg_set $nmea_format $time_offset
}

start() {
	echo "==BU:onu-start t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1
	# WATCHDOG recovery net (task #51): confirm the dead-man is ARMED before the risky
	# datapath bring-up (user is remote; a kernel hang must auto-recover). procd owns +
	# pets /dev/watchdog0; a hang stops petting -> HW reset (~30-86s) -> U-Boot -> stock.
	# Read-only status log (does NOT open the wdt fd procd holds) — no datapath effect.
	if [ -c /dev/watchdog0 ]; then
		echo "==BU:watchdog ARMED /dev/watchdog0 present; $(ubus call system watchdog 2>/dev/null | tr -d '\n\t ' || echo 'ubus-na')" > /dev/console 2>&1
	else
		echo "==BU:watchdog WARNING /dev/watchdog0 ABSENT - no dead-man recovery net" > /dev/console 2>&1
	fi
	local cfg="ethernet"
	local bUNI_PortEnable0
	local bUNI_PortEnable1
	local bUNI_PortEnable2
	local bUNI_PortEnable3
	local nPeNumber
	local fw="falcon_gpe_fw.bin"

	config_load gpon

	config_get bUNI_PortEnable0 "$cfg" bUNI_PortEnable0
	config_get bUNI_PortEnable1 "$cfg" bUNI_PortEnable1
	config_get bUNI_PortEnable2 "$cfg" bUNI_PortEnable2
	config_get bUNI_PortEnable3 "$cfg" bUNI_PortEnable3

	config_get nPeNumber "gpe" nPeNumber

	ploam_config

	# config GTC
	gtc_config

	# download GPHY firmware, if file is available
	[ -f /lib/firmware/phy11g.bin -o -f /lib/firmware/a1x/phy11g.bin -o -f /lib/firmware/a2x/phy11g.bin ] && onu langfd "phy11g.bin"

	# log the enabled hw modules before gpe_init, for debugging purpose
	cat /proc/driver/onu/sys

	# DIAGNOSTIC: the 'no_gpei' kernel bootarg skips the entire GPE datapath init
	# (PE firmware + line enable). No PE fw => the GPE hardware watchdog never arms
	# => the box SURVIVES an incomplete datapath, so we can observe the SGMII lane
	# sync (carrier) over time instead of being reset ~24s after gpei. optic (S60)
	# and lan.sh SGMII (S64) still run, so the lane still comes up. Bench-only.
	if grep -qw no_gpei /proc/cmdline 2>/dev/null; then
		echo "[onu.sh] no_gpei bootarg set: SKIPPING gpei/onules (survivable SGMII diagnostic)"
		nmea_config
		return 0
	fi

	# init GPE
	[ -f /lib/firmware/hgu/falcon_gpe_fw1.bin ] && fw="falcon_gpe_fw1.bin"
	onu gpei $fw 1 1 1 $bUNI_PortEnable0 $bUNI_PortEnable1 $bUNI_PortEnable2 $bUNI_PortEnable3 $bUNI_PortEnable0 $bUNI_PortEnable1 $bUNI_PortEnable2 $bUNI_PortEnable3 1 1 0 $nPeNumber 0 0 $(falcon_olt_type_get)
	echo "==BU:onu-gpei-done t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	nmea_config
	echo "==BU:onu-nmea-done t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	if [ -f "/etc/config/.fttdp" ]; then
		# for FTTdp: 8800 segments
		onu gpe_shared_buffer_cfg_set 1024 8800 8800 8800 8800
	else
		# default TMU goth = 3000 segments
		onu gpe_shared_buffer_cfg_set 1024 12288 12288 12288 12288
	fi
	echo "==BU:onu-sharedbuf-done t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	# ⛔⛔ DO NOT RE-ADD `onu gpellme` HERE. REMOVED 2026-07-28 (S19o) — it was THE blocker.
	#
	# History: added 2026-07-17, when omcid built NOTHING (task #43 was still open) and so
	# never enabled the GPE low-level modules itself. Without them FSQM stays INIT-only
	# (free-list built by 'gpei' but FSQM_CTRL_ACT_EN never set) -> fsqm_segment_alloc()
	# returns NIL -> "ooops, can't get enough segments" -> every frame dropped. The
	# workaround was correct FOR THAT STATE and is now obsolete and actively harmful.
	#
	# Why it must stay gone (measured on r35, boot_20260728_194008):
	#   * STOCK NEVER CALLS gpellme — verified: no `gpellme` / `gpe_low_level_modules_enable`
	#     anywhere under unpacked/device_gpon_stack/{etc,opt}. Stock calls only `gpei`.
	#     omcid itself issues FIO_GPE_LOW_LEVEL_MODULES_ENABLE during its datapath build.
	#   * Since #43 was fixed, omcid DOES run that build (549 ioctls). Our pre-enable turned
	#     omcid's own call into a DOUBLE-ENABLE, and `gpe_low_level_modules_enable` returns
	#     -3009 (GPE_STATUS_VALUE_LL_MODULE_ENABLE_ERR) when any module is already enabled.
	#     That return is FAITHFUL — the oracle does exactly the same (epilogue 0x22900
	#     `move $2,$22`, $22 init 0 @0x22628, set to -0xbc1 on every already-enabled arm).
	#   * omcid treats -3009 as FATAL: `[omcid] ERROR(-3009) OMCI daemon initialize failed`
	#     -> unwinds its whole MIB -> exit 63 -> procd "crash loop 6 crashes" -> omcid DOWN
	#     for the rest of the boot. That is why the clone showed carrier=0 / rx_packets=0 /
	#     empty exception table: no omcid, no punt config. -3009 is emitted ONLY by this one
	#     function (all 11 sites in drv_onu_gpe.c gpe_low_level_modules_enable), so the
	#     attribution is unambiguous.
	# The FSQM window between `gpei` and omcid's build now exists on the clone exactly as it
	# does on stock, which survives it. If frames are lost in that window, that is a MISSED
	# FAITHFUL STEP to find — not a reason to bring this call back.
	echo "==BU:onu-gpellme-SKIPPED-stock-parity t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	if [ $(falcon_goi_calibrated_get) -ge 1 ]; then
		onu gtc_watchdog_set 1
	fi
	echo "==BU:onu-watchdog-done t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	# S19c 2026-07-28: do NOT enable the line here. Stock scripts never do —
	# omcid enables it internally (FIO_ONU_LINE_ENABLE_SET(1)) inside
	# omci_api_start, and CRITICALLY it first checks FIO_ONU_LINE_ENABLE_GET:
	# if the line is ALREADY enabled it returns early and SKIPS its entire
	# egress/exception-queue build (LOW_LEVEL_MODULES_ENABLE, exception queues
	# 15/19/21/22/28/0 -> 176/180/181, egress queues 160-183, egress port 68,
	# ANI exception meter). Our old `onu onules 1` (no-omcid-era scaffolding)
	# was therefore starving the datapath build. omcid runs with -g1 now.
	echo "==BU:onu-onules-left-to-omcid t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1

	/opt/lantiq/bin/config_onu ignore
	echo "==BU:onu-complete t=$(cut -d' ' -f1 /proc/uptime)" > /dev/console 2>&1
}

stop() {
	# disable line
	onu onules 0
}
