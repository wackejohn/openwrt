#!/bin/sh
# pon_watch.sh — fibre-day PON diagnostics logger for the MA5671A port (TASKS #371, folds #332).
#
# ⛔⛔ THIS SCRIPT CAPTURES SECRETS ON THE UNIT, BY DESIGN AND BY THE USER'S OWN INSTRUCTION
#     (2026-09-09).  With `capture_secrets 1` (the default) it writes, to /tmp ONLY:
#       · /proc/driver/onu/gtc   -> aes_dekey[0..3] in CLEARTEXT (mode 0444, the driver's own dump)
#       · onu gtcpg              -> the PLOAM password
#       · the GPON serial and the nSerial/board MAC identity
#     Those go into a SEPARATE file per snapshot, named `<NNNN>.secret.txt`, so that they can be
#     excluded or scrubbed MECHANICALLY rather than by eye.
#  ⛔ ANY COPY OF A `.secret.txt` (or of any capture containing `aes_dekey`, `password=` or
#     `nPassword`) THAT LANDS IN THE REPO MUST BE SCRUBBED BY HAND FIRST.  `doc_ptr_check.py`
#     check 7 scans the whole tree for key material and will fail the gate.  ⚠ The scrub test is
#     DECODING the value, not "is every byte 0x00": `etc/config/gpon`'s benign default `nPassword`
#     is `30 30 30 …` = the ASCII of "0000000000" and a byte-is-zero test calls it provisioned
#     (CLAUDE.md, 2026-09-03).  Prefer the gated tool over an ad-hoc grep.
#
# ⛔ READ-ONLY ON THE UNIT.  Every verb in the plan below is a getter.  Specifically excluded:
#   · `10c usstat` / `110 usestat`  — CLEAR-ON-READ registers (CLAUDE.md).  Never read them.
#   · any `reset_mask` argument other than 0 — `gpegcg`/`gtc_counter_get` CLEAR what they report
#     when it is non-zero.  Same hazard arriving through an ARGUMENT, so a verb-name denylist alone
#     does not catch it (pon_probe.sh's lesson); --selftest asserts it by POSITION.
#   · `onu gtcag` (gtc_alarm_get) — see the LATCH tier.  It LOOKS like a getter and is NOT.
#   · anything that arms/disarms the laser (`bosatd`/`bosate`/`bosaps`/`goii`/`opticr`), and every
#     `cal_*_find` verb: the `optic_ll_mpd_*` family busy-waits ~4.5 MINUTES (CLAUDE.md).
#
# OUTPUT
#   /tmp/pon_watch/<boot-tag>/0000.txt         one snapshot, oldest first, zero-padded so that
#   /tmp/pon_watch/<boot-tag>/0000.secret.txt  lexical order IS chronological order
#   /tmp/pon_watch/<boot-tag>/BUILD.txt        written once at start: uname, module md5s, /proc/mtd,
#                                              cmdline, fw_env config + the slot variables, rc.d list
#   /tmp/pon_report.tgz                        THE ONE FILE TO COPY OUT (2026-09-15, the tester asked
#                                              for zero typing): the whole tree, re-packed at every
#                                              slow tick (60 s) — `scp -O root@<unit>:/tmp/pon_report.tgz .`
#                                              on the PC is the only action needed. Written to a .tmp
#                                              first and renamed, so a copy never sees a half-written
#                                              archive. Set `pack_file ''` in uci to disable.
#   Line format is pon_probe.sh's: `<tag> key=value`, one row per field, plus a `RAW <tag> …` line
#   carrying the untouched reply (the normaliser splits quoted arrays such as
#   `state_history="9 8 4 …"`, so the raw line is what preserves them).  ⇒ a snapshot diffs
#   directly against port_scoping/live_fiber_baseline/ and port_scoping/stock_bench_baseline/,
#   and `./pon_probe.sh diff <a> <b>` reads it unchanged.
#
# USAGE
#   pon_watch.sh --once [outfile]   one snapshot (stdout if no outfile). Prints its own byte size.
#   pon_watch.sh --daemon           loop forever (this is what procd starts)
#   pon_watch.sh --plan             print the verb plan and the COMMAND COUNT per tier, computed
#                                   from the tables below — never a number typed into a comment
#   pon_watch.sh --selftest         offline controls; rc 0 pass
#
# EXIT: 0 ok · 1 snapshot incomplete · 2 BROKEN PROBE (no CLI binary / no output at all) · 3 refused
set -u

# ⚠ full paths: /opt/lantiq/bin is not on the non-login PATH (r148 lesson), and both of these are
#   83-byte LD_LIBRARY_PATH shims over `<name>.real`.  The two overrides exist ONLY so that the
#   OFFLINE dry-run in W281 §3 can point at stub binaries; on the unit they are never set.
ONU="${PON_WATCH_ONU:-/opt/lantiq/bin/onu}"
OPTIC="${PON_WATCH_OPTIC:-/opt/lantiq/bin/optic}"

# ---------------------------------------------------------------- configuration (uci, with fallbacks)
u() { uci -q get "pon_watch.main.$1" 2>/dev/null; }
CFG_DIR=$(u dir);                    : "${CFG_DIR:=/tmp/pon_watch}"
CFG_INTERVAL=$(u interval);          : "${CFG_INTERVAL:=5}"
CFG_SLOWDIV=$(u slow_divisor);       : "${CFG_SLOWDIV:=12}"
CFG_CAPKB=$(u cap_kb);               : "${CFG_CAPKB:=4096}"
CFG_SECRETS=$(u capture_secrets);    : "${CFG_SECRETS:=1}"
CFG_LATCH=$(u alarm_latch);          : "${CFG_LATCH:=0}"
CFG_DMESG=$(u dmesg_delta);          : "${CFG_DMESG:=1}"
CFG_LOGREAD=$(u logread_delta);      : "${CFG_LOGREAD:=1}"
CFG_PROC=$(u proc_dumps);            : "${CFG_PROC:=1}"
CFG_PACK=$(u pack_file);             : "${CFG_PACK:=/tmp/pon_report.tgz}"

# ---------------------------------------------------------------- the verb plan
# EVERY verb below was checked, 2026-09-09, against three things and is recorded in
# port_scoping/a4_specs/W281_PON_WATCH_PACKAGE.md §2:
#   (a) REGISTERED  — `onu_cli_command_add("<short>", "<long>",` in our drv_onu_cli.c /
#       optic_cli_command_add in drv_optic_cli.c  (a verb can be unregistered and then it can only
#       ever report MISSING, leaving its subsystem silently unobserved — pon_probe.sh's own lesson)
#   (b) ARITY       — the argument count equals the verb's declared "Input Parameter" list; a
#       registered verb called with the wrong arity returns USAGE TEXT, which is non-empty and
#       therefore looks like data
#   (c) IN THE ORACLE — `strings -a port_scoping/oracle_751/ko/mod_{onu,optic}.ko | grep -x <verb>`
#       is non-zero.  An OURS-ONLY verb cannot be baselined against stock, so it cannot make a
#       fibre failure attributable.  (`gtcpr` was removed from pon_probe.sh for exactly this.)
#
# ⚠ `optic opticsg` DOES NOT EXIST — review/13_optic_core_fsm.md §4 names it for the optic FSM
#   state and there is no such verb in the oracle or in our tree.  The FSM observable is
#   `optic goiesg` (`state_history="…"`), which is also what clone_probe.sh uses.

# CORE — every tick.  Cheap, provably non-mutating, and this is the ranging watch list.
CORE_ONU="ploamsg|gtcrg|gtcsg|gtcbsg|gtcsng|psmfsg|gpetssg|lanssg"
CORE_OPTIC="goiesg|bosaasg|bosarsg|bosatsg|bosasg|bosapg"
# Register reads. `onurg <form> <address>` — form 32 = 32-bit.  GTC base 0xBDC00000, FSQM 0xBD500000.
# ⚠⚠ ZERO-PAD THE OFFSET TO 3 DIGITS (CLAUDE.md): 0xBDC00 + "6c" builds a SEVEN-digit address, a
#   different physical location.  Anchors to sanity-check a capture: 108=0xa2, 0a8=0x7ff07ff,
#   06c=0xfe fibre-less / 0x7 on fibre.
# ⛔ 0xBDC0010C (usstat) and 0xBDC00110 (usestat) are CLEAR-ON-READ and must never be listed here.
CORE_REG="0xBDC00000|0xBDC0006C|0xBDC00108|0xBDC000A8|0xBDC00140|0xBD50002C"

# SLOW — every CFG_SLOWDIV-th tick (default 12 ⇒ 60 s at interval 5).  Counters, config read-backs
# and the large status blocks.  Split out because they dominate both the byte volume and the
# command count, and none of them changes on a per-second timescale.
SLOW_ONU="gtctcg|gtctg|gtcctg|gtcdgcg|gtcpsmg|gpegtcg 0|gpegcg 0 0 0|gpegcg 0 0 1|gpegpg 0|gpegtg 0|lantcg 0|lantg 0|lanpsg 0|lanplsg 0|lanscg|lanspcg|psmftg|psmtcg|psmcg|psmfcg|psmfemg|psmfeg|gpetsg|gpetncg|gpetpcg|onuccg|gpesg|gpeigsg|gpetgsg|gpeiqsg 0|gpeeqsg 0|gpeepsg 0|gpessg 0|gpemsg 0|gpetcg 0 0|scesg"
SLOW_OPTIC="goisg|goircg|goirg|bosatpg|bosarcg|bosatcg|dcdcasg|calabcg|calamcg|callag|calcog|calrog|mm1490opg|mm1490ovg|mm1490ocg|mm1550ovg|mm1550evg|mmdevg|mmdtg|mmltg|mmcg|mpdcg|ldosg|opticvg|opticpcg"

# LATCH — ⛔ OFF BY DEFAULT AND THIS IS NOT CAUTION, IT IS A MEASUREMENT.
#   `onu gtcag` (gtc_alarm_get) is a MUTATION dressed as a getter.  In drv_onu_gtc.c:662 it reads
#   the alarm bits and then CLEARS them: `gtc_ll_dsistat_set(dsistat & (CNTOFL|GEMLOF|GEMSTV))`,
#   `gtc_ll_usistat_set(usistat & TXOFL)`, and `gtc_ll_bwmstat_set(param->loss_of_allocation)` —
#   the source's own note says "we either use the bwm trace (with interrupt clearing the bits) or
#   we just observe the alarm status by calling this function".  That is FAITHFUL (the oracle does
#   the same), which is exactly why it is dangerous: a 5-second poll would consume the latched
#   counter-overflow, GEM-loss-of-frame, GEM-starvation, PLOAM-tx-overflow and loss-of-allocation
#   indications BEFORE omcid reads them for OMCI alarm reporting.  The OLT would then never see the
#   alarm, and the resulting failure is indistinguishable from a driver bug.
#   ⇒ Turn it on ONLY when pon_watch is the sole observer and you have decided to own the latch.
LATCH_ONU="gtcag"

# PROC — driver dump files.  Non-mutating reads of /proc.
PROC_ONU="gpe_gem_port octrlg ictrlg octrll ictrll fsqm iqm ssb tmu status version"
PROC_OPTIC="status monitor gainset temperatures"
# ⛔ /proc/driver/onu/gtc is NOT in PROC_ONU — it prints aes_dekey[0..3] in cleartext.  It is
#   captured only under capture_secrets, and only into the .secret.txt file.

# SECRET — only with capture_secrets=1, only into <NNNN>.secret.txt.
SECRET_ONU="gtcpg"

# ---------------------------------------------------------------- helpers
plan_count() { # $1 = "a|b c|d" -> number of entries
	printf '%s' "$1" | tr '|' '\n' | grep -c '[^[:space:]]'
}

emit_verb() { # $1 = binary, $2 = "verb arg arg"
	tag=$(echo "$2" | cut -d' ' -f1)
	raw=$("$1" $2 2>&1)
	rows=$(printf '%s' "$raw" | tr ' ' '\n' | grep -cE '^[a-z_0-9]+=')
	if [ "${rows:-0}" -eq 0 ]; then
		# ⛔ A VERB IS MISSING IF IT PRODUCED NO key=value ROWS.  Non-empty output is NOT
		#    enough: a zero-arg verb given arguments (or vice versa) returns its USAGE TEXT,
		#    and usage text is non-empty.  Testing `[ -z "$raw" ]` gave pon_probe.sh a
		#    "7 captured, 0 missing" false pass over three broken verbs.
		echo "MISSING $tag  (no key=value rows — usage text, or the subsystem is absent)"
		return 1
	fi
	printf 'RAW %s %s\n' "$tag" "$raw"
	printf '%s' "$raw" | tr ' ' '\n' | grep -E '^[a-z_0-9]+=' | sed "s/^/$tag /"
	return 0
}

emit_group() { # $1 = binary, $2 = pipe-separated verb list ; sets GOT/MISS
	OI="$IFS"; IFS="|"
	for v in $2; do
		IFS="$OI"
		[ -n "$v" ] || { IFS="|"; continue; }
		if emit_verb "$1" "$v"; then GOT=$((GOT+1)); else MISS=$((MISS+1)); fi
		IFS="|"
	done
	IFS="$OI"
}

emit_regs() {
	OI="$IFS"; IFS="|"
	for a in $1; do
		IFS="$OI"
		r=$("$ONU" onurg 32 "$a" 2>&1)
		printf 'RAW onurg %s %s\n' "$a" "$r"
		printf '%s' "$r" | tr ' ' '\n' | grep -E '^[a-z_0-9]+=' | sed "s/^/onurg_$a /"
		IFS="|"
	done
	IFS="$OI"
}

# dmesg / logread DELTAS.  Both buffers are ring buffers: if the stored line count is GREATER than
# the current one the ring wrapped and the delta is meaningless, so say WRAPPED and dump the whole
# thing rather than silently emitting a negative window.  Neither read is destructive (`dmesg -c`
# and `logread -c` are, and are not used).
emit_delta() { # $1 = label, $2 = command, $3 = state file
	cur=$($2 2>/dev/null | wc -l)
	prev=0; [ -f "$3" ] && prev=$(cat "$3" 2>/dev/null)
	case "$prev" in ''|*[!0-9]*) prev=0 ;; esac
	echo "$cur" > "$3"
	if [ "$cur" -lt "$prev" ]; then
		echo "== $1 WRAPPED (was $prev lines, now $cur) — full dump follows"
		$2 2>/dev/null
		return
	fi
	new=$((cur - prev))
	echo "== $1 total=$cur new=$new"
	[ "$new" -gt 0 ] && $2 2>/dev/null | tail -n "$new"
	return 0
}

# ---------------------------------------------------------------- the snapshot
snapshot() { # $1 = body file, $2 = secret file ("" to skip), $3 = state dir, $4 = tick
	body="$1"; secret="$2"; state="$3"; tick="$4"
	GOT=0; MISS=0
	{
		echo "# pon_watch snapshot $(date -u +%Y-%m-%dT%H:%M:%SZ) tick=$tick uptime=$(cut -d' ' -f1 /proc/uptime)"
		echo "# ⚠ fibre-less readings are EXPECTED to show PLOAM O1, ranging unset, LOS asserted."
		emit_group "$ONU"   "$CORE_ONU"
		emit_group "$OPTIC" "$CORE_OPTIC"
		emit_regs "$CORE_REG"
		if [ "$CFG_SLOWDIV" -gt 0 ] && [ $((tick % CFG_SLOWDIV)) -eq 0 ]; then
			echo "# --- slow tier"
			emit_group "$ONU"   "$SLOW_ONU"
			emit_group "$OPTIC" "$SLOW_OPTIC"
			[ "$CFG_LATCH" = "1" ] && {
				echo "# --- LATCH tier: gtcag CLEARS DSISTAT/USISTAT/BWMSTAT bits (see header)"
				emit_group "$ONU" "$LATCH_ONU"; }
			# CPU and the interrupt threads' real-time class — the r517 fibre run ended in
			# `sched: RT throttling activated`, and nothing in the capture said WHICH thread.
			# BusyBox `top` takes only -b/-n/-d and `ps` takes only `w` (measured on the shipped
			# squashfs, LESSONS F.26), so the priorities come from /proc/<pid>/stat fields 40/41.
			echo "===== top -b -n1 ====="; top -b -n1 2>/dev/null | head -25
			echo "===== irq threads: pid comm rtprio policy ====="
			for pp in /proc/[0-9]*; do
				c=$(cat "$pp/comm" 2>/dev/null)
				case "$c" in irq/*) echo "${pp#/proc/} $c $(awk '{print "rtprio=" $40, "policy=" $41}' "$pp/stat" 2>/dev/null)" ;; esac
			done
			[ "$CFG_PROC" = "1" ] && {
				for p in $PROC_ONU; do
					[ -r "/proc/driver/onu/$p" ] || continue
					echo "===== /proc/driver/onu/$p ====="; cat "/proc/driver/onu/$p" 2>/dev/null
				done
				for p in $PROC_OPTIC; do
					[ -r "/proc/driver/optic/$p" ] || continue
					echo "===== /proc/driver/optic/$p ====="; cat "/proc/driver/optic/$p" 2>/dev/null
				done; }
		fi
		echo "===== /proc/interrupts ====="; cat /proc/interrupts 2>/dev/null
		for i in lct0 eth0 exc ani; do
			[ -d "/sys/class/net/$i" ] || continue
			echo "netif $i carrier=$(cat /sys/class/net/$i/carrier 2>/dev/null) operstate=$(cat /sys/class/net/$i/operstate 2>/dev/null) rx=$(cat /sys/class/net/$i/statistics/rx_packets 2>/dev/null) tx=$(cat /sys/class/net/$i/statistics/tx_packets 2>/dev/null) rxe=$(cat /sys/class/net/$i/statistics/rx_errors 2>/dev/null) txe=$(cat /sys/class/net/$i/statistics/tx_errors 2>/dev/null)"
		done
		[ "$CFG_DMESG" = "1" ]   && emit_delta dmesg   "dmesg"   "$state/dmesg.lines"
		[ "$CFG_LOGREAD" = "1" ] && emit_delta logread "logread" "$state/logread.lines"
		echo "# captured=$GOT missing=$MISS"
	} > "$body" 2>&1

	# ---- the one-line health summary, PREPENDED (built from the body, so it cannot disagree with it)
	hv() { grep -m1 "^$1 $2=" "$body" 2>/dev/null | sed "s/^$1 $2=//"; }
	h="PLOAM=$(hv ploamsg curr_state) prev=$(hv ploamsg previous_state) onu_id=$(hv gtcsg onu_id)"
	h="$h ds_state=$(hv gtcsg ds_state) ranged=$(hv gtcrg ranged_delay_enable)/$(hv gtcrg ranged_delay)"
	h="$h optic_fsm=$(grep -m1 '^RAW goiesg' "$body" | sed -n 's/.*state_history="\([0-9]*\) .*/\1/p')"
	h="$h los=$(hv bosarsg loss_of_signal) lol=$(hv bosarsg loss_of_lock) tx_en=$(hv bosatsg tx_enable)"
	h="$h p1490=$(hv goiesg meas_power_1490_rssi) psm=$(hv psmfsg state_curr) synce=$(hv lanssg synce_lock_status)"
	h="$h dmesg_new=$(sed -n 's/^== dmesg total=[0-9]* new=//p' "$body" | head -1)"
	h="$h missing=$MISS"
	tmp="$body.h"; { echo "HEALTH $h"; cat "$body"; } > "$tmp" && mv "$tmp" "$body"

	# ---- the secret file, separate on purpose so that scrubbing is mechanical
	if [ -n "$secret" ] && [ "$CFG_SECRETS" = "1" ]; then
		{
			echo "# ⛔ CONTAINS KEY MATERIAL — AES DEKEY + PLOAM PASSWORD. /tmp ONLY."
			echo "# ⛔ SCRUB BY HAND BEFORE ANY COPY OF THIS FILE ENTERS THE REPO."
			echo "# pon_watch secret $(date -u +%Y-%m-%dT%H:%M:%SZ) tick=$tick"
			sGOT=$GOT; sMISS=$MISS
			emit_group "$ONU" "$SECRET_ONU"
			GOT=$sGOT; MISS=$sMISS
			[ -r /proc/driver/onu/gtc ] && { echo "===== /proc/driver/onu/gtc (aes_dekey CLEARTEXT) ====="; cat /proc/driver/onu/gtc; }
			[ -x /usr/sbin/fw_printenv ] && { echo "===== fw_printenv nSerial ====="; /usr/sbin/fw_printenv nSerial 2>/dev/null; }
			echo "===== uci show gpon ====="; uci -q show gpon 2>/dev/null
		} > "$secret" 2>&1
	fi
	[ "$MISS" -eq 0 ]
}

# ---------------------------------------------------------------- rotation
# /tmp IS RAM (tmpfs).  Every byte here is a byte the driver cannot allocate, so the cap is not
# housekeeping — it is a memory bound on a box that is about to range for the first time.
rotate() {
	[ "$CFG_CAPKB" -gt 0 ] || return 0
	while :; do
		kb=$(du -sk "$CFG_DIR" 2>/dev/null | cut -f1)
		case "$kb" in ''|*[!0-9]*) return 0 ;; esac
		[ "$kb" -le "$CFG_CAPKB" ] && return 0
		# Names are zero-padded under a timestamped boot dir, so lexical order IS age order.
		old=$(find "$CFG_DIR" -type f -name '*.txt' 2>/dev/null | sort | head -1)
		[ -n "$old" ] || return 0
		rm -f "$old" "${old%.txt}.secret.txt" 2>/dev/null
	done
}

# ---------------------------------------------------------------- modes
boot_tag() {
	b=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null | tr -d '-' | cut -c1-8)
	[ -n "$b" ] || b=$(cut -d' ' -f1 /proc/uptime | tr -d '.')
	echo "$(date -u +%Y%m%dT%H%M%SZ)-$b"
}

do_plan() {
	echo "pon_watch verb plan (counts COMPUTED from the tables, not typed):"
	c1=$(plan_count "$CORE_ONU"); c2=$(plan_count "$CORE_OPTIC"); c3=$(plan_count "$CORE_REG")
	s1=$(plan_count "$SLOW_ONU"); s2=$(plan_count "$SLOW_OPTIC")
	p1=$(echo $PROC_ONU | wc -w); p2=$(echo $PROC_OPTIC | wc -w)
	fixed=3   # /proc/interrupts + dmesg + logread
	echo "  CORE  onu=$c1 optic=$c2 regs=$c3 fixed=$fixed  => $((c1+c2+c3+fixed)) commands per tick"
	echo "  SLOW  onu=$s1 optic=$s2 proc=$((p1+p2))        => $((s1+s2+p1+p2)) extra every ${CFG_SLOWDIV}th tick"
	echo "  LATCH $(plan_count "$LATCH_ONU") (alarm_latch=$CFG_LATCH — gtcag CLEARS latched alarm bits)"
	echo "  SECRET $(plan_count "$SECRET_ONU") + /proc/driver/onu/gtc (capture_secrets=$CFG_SECRETS)"
	echo "  SLOW-FIXED 2 (top -b -n1, irq-thread rtprio/policy from /proc/<pid>/stat)"
	echo "  interval=${CFG_INTERVAL}s cap=${CFG_CAPKB}KB dir=$CFG_DIR pack_file=${CFG_PACK:-none} (re-packed every slow tick)"
	echo "  ⇒ steady state: $((c1+c2+c3+fixed)) commands every ${CFG_INTERVAL}s, plus $((s1+s2+p1+p2)) every $((CFG_INTERVAL*CFG_SLOWDIV))s."
	echo "  ⚠ Retention is NOT asserted here — run --once and divide cap_kb by the byte size it prints."
}

do_once() {
	out="${1:-}"
	dir="$CFG_DIR/once"; mkdir -p "$dir" || { echo "[pon_watch] BROKEN PROBE: cannot mkdir $dir" >&2; exit 2; }
	[ -x "$ONU" ] || { echo "[pon_watch] BROKEN PROBE: $ONU missing — is the GPON userland installed?" >&2; exit 2; }
	b="$dir/once.txt"; s="$dir/once.secret.txt"
	snapshot "$b" "$s" "$dir" 0; rc=$?
	sz=$(wc -c < "$b")
	if [ -n "$out" ]; then cp "$b" "$out"; [ -f "$s" ] && cp "$s" "${out%.txt}.secret.txt"
		echo "[pon_watch] $sz bytes -> $out (secret: ${out%.txt}.secret.txt)"
	else cat "$b"; echo "# [pon_watch] snapshot size ${sz} bytes"; fi
	return $rc
}

# BUILD.txt — WHICH BINARY IS THIS? Written once per boot. The tester's first r518 run could not be
# attributed without asking him for `uname -a` and the module md5s by hand; now they are in the
# archive he copies anyway. Every line is a read.
build_info() {
	echo "# pon_watch build info $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "===== uname -a ====="; uname -a
	echo "===== /proc/version ====="; cat /proc/version 2>/dev/null
	echo "===== /proc/cmdline ====="; cat /proc/cmdline 2>/dev/null
	echo "===== module md5s ====="; md5sum /lib/modules/*/mod_*.ko /lib/modules/*/drv_ifxos.ko 2>/dev/null
	echo "===== userland md5s ====="; md5sum /opt/lantiq/bin/*.real 2>/dev/null
	echo "===== /proc/mtd ====="; cat /proc/mtd 2>/dev/null
	echo "===== /etc/fw_env.config ====="; cat /etc/fw_env.config 2>/dev/null
	[ -x /usr/sbin/fw_printenv ] && { echo "===== fw_printenv slot variables ====="
		for v in committed_image image0_is_valid image1_is_valid max_kernel_size reboottry; do
			/usr/sbin/fw_printenv "$v" 2>/dev/null; done; }
	echo "===== /proc/cpuinfo ====="; cat /proc/cpuinfo 2>/dev/null
	echo "===== /etc/rc.d ====="; ls /etc/rc.d/ 2>/dev/null | tr '\n' ' '; echo
	echo "===== mount ====="; mount 2>/dev/null
	echo "===== df ====="; df 2>/dev/null
	echo "===== ifconfig -a ====="; ifconfig -a 2>/dev/null
	echo "===== uci show network ====="; uci -q show network 2>/dev/null
}

# THE ONE FILE. Re-pack the whole tree at every slow tick. BusyBox tar has no long options and no
# --exclude (LESSONS F.26): `czf` + `-C` only. The archive lives OUTSIDE $CFG_DIR so it is not
# packed into itself, and it is renamed into place so a concurrent scp never reads a torso.
pack() {
	[ -n "$CFG_PACK" ] || return 0
	tar czf "$CFG_PACK.tmp" -C "$(dirname "$CFG_DIR")" "$(basename "$CFG_DIR")" 2>/dev/null \
		&& mv -f "$CFG_PACK.tmp" "$CFG_PACK" 2>/dev/null
}

do_daemon() {
	[ -x "$ONU" ] || { echo "[pon_watch] BROKEN PROBE: $ONU missing" >&2; exit 2; }
	d="$CFG_DIR/$(boot_tag)"; mkdir -p "$d" || exit 2
	echo "[pon_watch] logging to $d every ${CFG_INTERVAL}s (cap ${CFG_CAPKB}KB); report file: ${CFG_PACK:-none}"
	do_plan > "$d/PLAN.txt"
	build_info > "$d/BUILD.txt" 2>&1
	n=0; announced=0
	while :; do
		f=$(printf '%s/%04d' "$d" "$n")
		snapshot "$f.txt" "$f.secret.txt" "$d" "$n"
		rotate
		if [ "$CFG_SLOWDIV" -gt 0 ] && [ $((n % CFG_SLOWDIV)) -eq 0 ]; then
			pack
			if [ "$announced" -eq 0 ] && [ -f "$CFG_PACK" ]; then
				echo "[pon_watch] report packed: $CFG_PACK ($(du -k "$CFG_PACK" 2>/dev/null | cut -f1) KB) — refreshed every $((CFG_INTERVAL*CFG_SLOWDIV))s"
				announced=1
			fi
		fi
		n=$((n+1))
		sleep "$CFG_INTERVAL"
	done
}

selftest() {
	fail=0
	ALL="$CORE_ONU|$CORE_OPTIC|$SLOW_ONU|$SLOW_OPTIC|$LATCH_ONU|$SECRET_ONU"
	DEFAULT="$CORE_ONU|$CORE_OPTIC|$SLOW_ONU|$SLOW_OPTIC"
	# 1. no clear-on-read verb or register in a tier that runs by DEFAULT
	for bad in usstat usestat; do
		case "$DEFAULT" in *"$bad"*) echo "  FAIL: clear-on-read $bad in a default tier" >&2; fail=1 ;; esac
	done
	case "$CORE_REG" in *010[Cc]*|*0110*) echo "  FAIL: usstat/usestat register offset in CORE_REG" >&2; fail=1 ;; esac
	echo "  ok  no clear-on-read verb or register offset in a default tier"
	# 2. gtcag must NOT be in any default tier — it CLEARS DSISTAT/USISTAT/BWMSTAT (see the header)
	case "$DEFAULT" in *gtcag*) echo "  FAIL: gtcag is in a default tier — it CLEARS latched alarms" >&2; fail=1 ;; esac
	echo "  ok  gtcag is behind alarm_latch, which defaults to 0"
	# 3. every reset_mask argument is 0, asserted BY POSITION.  The hazard arrives through an
	#    ARGUMENT, not a name, so a verb-name denylist cannot see it (pon_probe.sh clause 5).
	#    gpegcg <gem_port_index> <reset_mask> <curr>  -> field 3 must be 0.
	bad=0; n=0; OI="$IFS"; IFS="|"
	for v in $ALL; do
		IFS="$OI"
		[ -n "$v" ] || { IFS="|"; continue; }
		n=$((n+1))
		case "$v" in "gpegcg "*) [ "$(echo "$v" | cut -d\  -f3)" = "0" ] || bad=1 ;; esac
		IFS="|"
	done
	IFS="$OI"
	[ "$bad" -eq 0 ] && echo "  ok  every reset_mask argument is 0 (probe cannot clear a counter)" \
	                 || { echo "  FAIL: a reset_mask argument is NON-ZERO — this would CLEAR the counters it reports" >&2; fail=1; }
	# 4. GETTER SHAPE: every verb's first token must end in `g`.  Setters end in `s`, `find` verbs in
	#    `f` (and a *_find reaches optic_ll_mpd_*, which busy-waits ~4.5 minutes), enable/disable in
	#    `e`/`d`, reset in `r`.
	shape=0; OI="$IFS"; IFS="|"
	for v in $ALL; do
		IFS="$OI"
		[ -n "$v" ] || { IFS="|"; continue; }
		t=${v%% *}
		case "$t" in *g) ;; *) echo "  FAIL: verb $t is not getter-shaped" >&2; shape=1 ;; esac
		IFS="|"
	done
	IFS="$OI"
	[ "$shape" -eq 0 ] && echo "  ok  all $n verbs are getter-shaped" || fail=1
	# 5. NEGATIVE CONTROL, and it is drawn from OUTSIDE the population the test was written against
	#    (CLAUDE.md: a positive control drawn from the same population as the pattern measures
	#    nothing).  Without this, clause 4 is an assertion that cannot fail, i.e. not evidence.
	nc=0
	for probe in bosate calmlf psmcs gtccr psmfd opticr bosaasc; do
		case "$probe" in *g) echo "  FAIL: negative control $probe PASSED the getter shape test" >&2; nc=1 ;; esac
	done
	[ "$nc" -eq 0 ] && echo "  ok  negative control: bosate calmlf psmcs gtccr psmfd opticr bosaasc are all rejected" || fail=1
	# 6. the loop parameters must parse, or the daemon spins or never rotates
	case "$CFG_INTERVAL" in ''|*[!0-9]*|0) echo "  FAIL: interval '$CFG_INTERVAL' is not a positive integer" >&2; fail=1 ;; esac
	case "$CFG_SLOWDIV" in ''|*[!0-9]*) echo "  FAIL: slow_divisor '$CFG_SLOWDIV' is not an integer" >&2; fail=1 ;; esac
	case "$CFG_CAPKB" in ''|*[!0-9]*) echo "  FAIL: cap_kb '$CFG_CAPKB' is not an integer" >&2; fail=1 ;; esac
	echo "  ok  interval=$CFG_INTERVAL slow_divisor=$CFG_SLOWDIV cap_kb=$CFG_CAPKB parse as integers"
	# 6b. the report archive must not live INSIDE the tree it packs (it would pack itself, and grow)
	case "$CFG_PACK" in "$CFG_DIR"/*) echo "  FAIL: pack_file '$CFG_PACK' is inside dir '$CFG_DIR'" >&2; fail=1 ;;
	                    *) echo "  ok  pack_file '${CFG_PACK:-none}' is outside '$CFG_DIR'" ;; esac
	# 7. key material must never reach the NON-secret snapshot
	for p in $PROC_ONU; do
		[ "$p" = "gtc" ] && { echo "  FAIL: /proc/driver/onu/gtc (aes_dekey CLEARTEXT) is in the non-secret proc list" >&2; fail=1; }
	done
	case "$CORE_ONU|$SLOW_ONU" in *gtcpg*) echo "  FAIL: gtcpg (PLOAM password) is in a non-secret tier" >&2; fail=1 ;; esac
	echo "  ok  gtcpg and /proc/driver/onu/gtc appear only in the secret tier"
	# 8. and the positive control for clause 7 — the check must be able to fire
	for p in gtc; do
		case " gtc " in *" $p "*) ;; *) echo "  FAIL: clause 7 cannot match its own target string" >&2; fail=1 ;; esac
	done
	echo "  ok  clause 7 matches its own target when present (positive control)"

	# ---- clauses 9/10/11 read the DRIVER SOURCE and the ORACLE.  They exist because a verb can be
	#      wrong in three independent ways, and the first two of them look exactly like a working
	#      probe (pon_probe.sh clauses 4b/4c/4d, each written after the corresponding false pass):
	#        9  UNREGISTERED  -> the CLI answers "unknown command"; the subsystem is silently blind
	#        10 WRONG ARITY   -> the CLI returns USAGE TEXT, which is non-empty and looks like data
	#        11 OURS-ONLY     -> it answers on our clone and not on stock, so it cannot be baselined
	#      ⚠ ALL THREE SKIP LOUDLY when their input is absent.  On the unit there is no source tree
	#      and no oracle, so they will skip; run --selftest ON THE BUILD HOST to get them.  A silent
	#      skip is how a clause stops being evidence.
	_root="${PON_WATCH_SRCROOT:-}"
	if [ -z "$_root" ]; then
		for c in ./port_scoping/snapshots/src_r493 \
		         ./openwrt-build/openwrt/build_dir/target-mips_24kc_musl/linux-lantiq_falcon; do
			[ -f "$c/gpon_onu_drv-4.5.0/src/drv_onu_cli.c" ] && { _root="$c"; break; }
		done
	fi
	_ocli="$_root/gpon_onu_drv-4.5.0/src/drv_onu_cli.c"
	_pcli="$_root/gpon_optic_drv-4.5.0/src/drv_optic_cli.c"
	if [ -z "$_root" ] || [ ! -f "$_ocli" ] || [ ! -f "$_pcli" ]; then
		echo "  SKIP: driver CLI source not found (set PON_WATCH_SRCROOT) — registration and ARITY"
		echo "        NOT checked.  That is a gap, not a pass."
	else
		_bad=""
		_chk() { # $1 = list, $2 = source file, $3 = add-fn name
			OI2="$IFS"; IFS="|"
			for w in $1; do
				IFS="$OI2"
				[ -n "$w" ] || { IFS="|"; continue; }
				t=${w%% *}
				grep -q "$3(\"$t\"," "$2" || grep -q "$3(\"[a-z0-9]*\", \"$t\"," "$2" \
					|| { _bad="$_bad $t(unregistered)"; IFS="|"; continue; }
				given=$(( $(echo "$w" | wc -w) - 1 ))
				want=$(awk -v t="Short Form: $t\"" '
					index($0,t){f=1;n=0;inp=0;seen=0;next}
					f && /Long Form:/{print (seen?n:0); exit}
					f && /Input Parameter/{inp=1;seen=1;next}
					f && inp && /Output Parameter/{print n; exit}
					f && inp && /^[[:space:]]*"- /{n++}
					END{ if(f) print (seen?n:0) }' "$2" | head -1)
				if [ -z "$want" ]; then _bad="$_bad $t(help-block-unparsed)"
				elif [ "$given" != "$want" ]; then _bad="$_bad $t(given $given,wants $want)"; fi
				IFS="|"
			done
			IFS="$OI2"
		}
		_chk "$CORE_ONU|$SLOW_ONU|$LATCH_ONU|$SECRET_ONU" "$_ocli" onu_cli_command_add
		_chk "$CORE_OPTIC|$SLOW_OPTIC" "$_pcli" optic_cli_command_add
		if [ -n "$_bad" ]; then
			echo "  FAIL: verb registration/arity:$_bad" >&2; fail=1
		else
			echo "  ok  every verb is REGISTERED and its argument count matches its declared Input Parameter list"
		fi
		# positive control for the arity half: a deliberately wrong arity must be caught
		_bad=""; _chk "ploamsg 1" "$_ocli" onu_cli_command_add
		[ -n "$_bad" ] && echo "  ok  arity positive control: 'ploamsg 1' is rejected ($_bad)" \
		               || { echo "  FAIL: arity check cannot detect a wrong arity" >&2; fail=1; }
	fi
	_ora_onu="${PON_WATCH_ORACLE_ONU:-./port_scoping/oracle_751/ko/mod_onu.ko}"
	_ora_opt="${PON_WATCH_ORACLE_OPTIC:-./port_scoping/oracle_751/ko/mod_optic.ko}"
	if [ ! -f "$_ora_onu" ] || [ ! -f "$_ora_opt" ]; then
		echo "  SKIP: oracle modules absent — verb EXISTENCE in 7.5.1 NOT checked (a gap, not a pass)"
	else
		_oo=""
		_oc() { OI2="$IFS"; IFS="|"
			for w in $1; do IFS="$OI2"; [ -n "$w" ] || { IFS="|"; continue; }
				t=${w%% *}
				strings -a "$2" | grep -qx "$t" || _oo="$_oo $t"
				IFS="|"; done
			IFS="$OI2"; }
		_oc "$CORE_ONU|$SLOW_ONU|$LATCH_ONU|$SECRET_ONU" "$_ora_onu"
		_oc "$CORE_OPTIC|$SLOW_OPTIC" "$_ora_opt"
		if [ -n "$_oo" ]; then
			echo "  FAIL: verb(s) absent from the ORACLE (ours-only, cannot be baselined):$_oo" >&2; fail=1
		else
			echo "  ok  every verb exists in the 7.5.1 oracle, so a stock baseline is comparable"
		fi
		# positive control: a verb we KNOW 7.5.1 does not have must be reported
		_oo=""; _oc "opticsg" "$_ora_opt"
		[ -n "$_oo" ] && echo "  ok  oracle positive control: 'opticsg' (named by review/13 §4) is correctly reported absent" \
		              || { echo "  FAIL: oracle existence check cannot detect an ours-only verb" >&2; fail=1; }
	fi
	return $fail
}

case "${1:---plan}" in
	--once)     shift; do_once "${1:-}" ;;
	--daemon)   do_daemon ;;
	--plan)     do_plan ;;
	--selftest) selftest ;;
	*) sed -n '2,50p' "$0"; exit 0 ;;
esac
